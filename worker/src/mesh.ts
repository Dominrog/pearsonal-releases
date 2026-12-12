import { Ring, newPairKey } from "./ring";

const limit = 8;
export const meshLeaseMs = 90_000;
const ringLeaseMs = 45_000;
export const ringWaitingLeaseMs = 90_000;
export type Topology = "mesh" | "ring";

type MeshMember = { id: number; fingerprint: string };
type Pair = {
  peer_id: number;
  fingerprint: string;
  key: string;
  endpoint: string | null;
  own_endpoint: string | null;
};
export type PairUpdate = { peer: number; key: string; endpoint: string };

/** Formats the candidates a client can use to reach its neighbor. */
function peerCandidates(peer: Pair): string {
  if (peer.endpoint === null) return "-";
  const remote = peer.endpoint.split(" ");
  const own = peer.own_endpoint?.split(" ") ?? [];
  const advertised = remote.slice(0, 2);
  if (own.length >= 5 && remote.length >= 5 && own[2] !== "-" && remote[2] !== "-") {
    const samePublicIp = own[0] !== "-" && own[0] === remote[0];
    const sameIngress = own[4] !== "-" && own[4] === remote[4];
    if (samePublicIp || sameIngress) advertised.push(remote[2], remote[3]);
  }
  if (own[5] === "v6" && remote[5] === "v6") advertised.push(...remote.slice(5, 8));
  if (remote[0] === "-" && own.length < 5) return "-";
  return advertised.join(" ");
}

export class Mesh {
  constructor(private readonly storage: DurableObjectStorage) {}

  private get sql() {
    return this.storage.sql;
  }

  /** Checks whether the participant tables have been initialized. */
  private exists(): boolean {
    return this.sql.exec("SELECT 1 FROM sqlite_schema WHERE name = 'mesh_members'").toArray().length !== 0;
  }

  private get ring(): Ring {
    return new Ring(this.sql);
  }

  /** Reads which connection topology the current participants use. */
  private topology(): Topology {
    if (!this.sql.exec("SELECT 1 FROM sqlite_schema WHERE name = 'mesh_topology'").toArray().length)
      return "mesh";

    return this.sql.exec<{ mode: Topology }>("SELECT mode FROM mesh_topology WHERE id = 1")
      .toArray()[0]?.mode ?? "mesh";
  }

  participantCount(now: number): number {
    if (!this.exists()) return 0;
    return this.sql.exec<{ count: number }>(
      "SELECT COUNT(*) AS count FROM mesh_members WHERE expires > ?", now
    ).one().count;
  }

  /** Prepares the participant identity tables and indexes. */
  private ensureIdentities(): void {
    if (this.sql.exec("SELECT 1 FROM sqlite_schema WHERE name = 'mesh_identity_ids'").toArray().length) return;
    this.sql.exec(`
        CREATE TABLE mesh_identity_ids (
          id INTEGER PRIMARY KEY,
          resume BLOB NOT NULL UNIQUE
        );
        CREATE TABLE mesh_ring_order (
          ordinal INTEGER PRIMARY KEY AUTOINCREMENT,
          member_id INTEGER NOT NULL UNIQUE REFERENCES mesh_members(id) ON DELETE CASCADE
        );
        INSERT INTO mesh_identity_ids (id, resume) SELECT id, resume FROM mesh_members WHERE resume IS NOT NULL;
        INSERT INTO mesh_ring_order (member_id) SELECT id FROM mesh_members ORDER BY id;
    `);
  }

  /** Removes expired participants and reconciles the remaining ring. */
  private expire(now: number, mode: Topology): void {
    this.ensureIdentities();
    const removed = this.sql.exec("DELETE FROM mesh_members WHERE expires <= ? RETURNING id", now).toArray();
    if (removed.length && mode === "ring") this.ring.reconcile();
  }

  /** Expires stale records before checking whether the room is occupied. */
  hasMembers(now: number): boolean {
    if (!this.exists()) return false;
    this.expire(now, this.topology());
    return this.sql.exec("SELECT 1 FROM mesh_members LIMIT 1").toArray().length !== 0;
  }

  /** Registers or resumes a participant and allocates its pairings. */
  join(fingerprint: string, resume: ArrayBuffer | null, now: number, mode: Topology) {
    return this.storage.transactionSync(() => {
      this.sql.exec(`
        CREATE TABLE IF NOT EXISTS mesh_members (
          id INTEGER PRIMARY KEY AUTOINCREMENT,
          token TEXT NOT NULL UNIQUE,
          fingerprint TEXT NOT NULL,
          resume BLOB UNIQUE,
          expires INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS mesh_pairs (
          low INTEGER NOT NULL REFERENCES mesh_members(id) ON DELETE CASCADE,
          high INTEGER NOT NULL REFERENCES mesh_members(id) ON DELETE CASCADE,
          key TEXT NOT NULL,
          low_endpoint TEXT,
          high_endpoint TEXT,
          PRIMARY KEY (low, high)
        );
        CREATE INDEX IF NOT EXISTS mesh_expiry ON mesh_members(expires);
        CREATE INDEX IF NOT EXISTS mesh_peer_high ON mesh_pairs(high);
        CREATE TABLE IF NOT EXISTS mesh_topology (
          id INTEGER PRIMARY KEY CHECK (id = 1),
          mode TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS ring_edges (
          low INTEGER NOT NULL,
          high INTEGER NOT NULL,
          wanted INTEGER NOT NULL DEFAULT 1,
          low_ready INTEGER NOT NULL DEFAULT 0,
          high_ready INTEGER NOT NULL DEFAULT 0,
          failed INTEGER NOT NULL DEFAULT 0,
          repair_for INTEGER,
          PRIMARY KEY (low, high),
          FOREIGN KEY (low, high) REFERENCES mesh_pairs(low, high) ON DELETE CASCADE
        );
        CREATE INDEX IF NOT EXISTS ring_peer_high ON ring_edges(high);
        CREATE INDEX IF NOT EXISTS ring_obsolete ON ring_edges(low, high) WHERE wanted = 0;
      `);

      const oldMode = this.topology();
      this.expire(now, oldMode);
      const occupied = this.sql.exec("SELECT 1 FROM mesh_members LIMIT 1").toArray().length !== 0;
      if (occupied && oldMode !== mode) return { status: 409, body: "other_topology_active" };
      if (!occupied) this.sql.exec("INSERT OR REPLACE INTO mesh_topology VALUES (1, ?)", mode);

      const members = mode === "mesh"
        ? this.sql.exec<{ id: number }>("SELECT id FROM mesh_members").toArray()
        : [];
      const previous = resume && this.sql.exec<{ id: number }>(
        "SELECT id FROM mesh_members WHERE resume = ?", resume,
      ).toArray()[0];
      if (!previous && members.length >= limit) return { status: 409, body: "mesh_full" };

      const token = crypto.randomUUID();
      const expires = now + (mode === "ring" ? ringWaitingLeaseMs : meshLeaseMs);
      if (previous) {
        this.sql.exec("UPDATE mesh_members SET token = ?, fingerprint = ?, expires = ? WHERE id = ?",
                      token, fingerprint, expires, previous.id);
        const adjacent = this.sql.exec<{ low: number; high: number }>(
          "SELECT low, high FROM mesh_pairs WHERE low = ? OR high = ?", previous.id, previous.id,
        ).toArray();
        for (const { low, high } of adjacent) {
          this.reset(low, high, mode);
        }
        if (mode === "ring") this.ring.prune();
        return { status: 200, body: `${previous.id} ${token}` };
      }

      const saved = resume && this.sql.exec<{ id: number }>(
        "SELECT id FROM mesh_identity_ids WHERE resume = ?", resume,
      ).toArray()[0];
      const { id } = this.sql.exec<{ id: number }>(
        "INSERT INTO mesh_members (id, token, fingerprint, resume, expires) VALUES (?, ?, ?, ?, ?) RETURNING id",
        saved ? saved.id : null, token, fingerprint, resume, expires,
      ).one();
      if (resume && !saved) this.sql.exec("INSERT INTO mesh_identity_ids VALUES (?, ?)", id, resume);
      for (const other of members) {
        this.sql.exec("INSERT INTO mesh_pairs (low, high, key) VALUES (?, ?, ?)",
                      Math.min(other.id, id), Math.max(other.id, id), newPairKey());
      }
      if (mode === "ring") {
        this.sql.exec("INSERT INTO mesh_ring_order (member_id) VALUES (?)", id);
        this.ring.reconcile();
      }
      return { status: 201, body: `${id} ${token}` };
    });
  }

  /** Replaces a pairing key when the peer retries that connection. */
  private reset(low: number, high: number, mode: Topology, expected?: string): boolean {
    const changed = this.sql.exec(`
      UPDATE mesh_pairs SET key = ?, low_endpoint = NULL, high_endpoint = NULL
      WHERE low = ? AND high = ? AND (? IS NULL OR key = ?)
      RETURNING low
    `, newPairKey(), low, high, expected ?? null, expected ?? null).toArray().length !== 0;
    if (changed && mode === "ring") {
      this.sql.exec("UPDATE ring_edges SET low_ready = 0, high_ready = 0, failed = ? WHERE low = ? AND high = ?",
                    expected ? 1 : 0, low, high);
      if (expected) {
        this.ring.bypassUnreachable(low);
        this.ring.bypassUnreachable(high);
      }
    }
    return changed;
  }

  /** Applies pairing updates, renews the lease, and returns current neighbors. */
  sync(token: string, updates: PairUpdate[], now: number, mode: Topology) {
    if (!this.exists() || this.topology() !== mode) return { status: 410, body: "session_expired" };
    return this.storage.transactionSync(() => {
      this.expire(now, mode);
      const own = this.sql.exec<MeshMember>(
        "SELECT id, fingerprint FROM mesh_members WHERE token = ?", token,
      ).toArray()[0];
      if (!own) return { status: 410, body: "session_expired" };

      let changed = false;
      for (const { peer, key, endpoint } of updates) {
        const low = Math.min(own.id, peer);
        const high = Math.max(own.id, peer);
        if (endpoint === "retry") {
          if (this.reset(low, high, mode, key)) changed = true;
        } else if (endpoint === "ready" && mode === "ring") {
          const field = own.id < peer ? "low_ready" : "high_ready";
          const other = own.id < peer ? "high_ready" : "low_ready";
          const ready = this.sql.exec(`
            UPDATE ring_edges SET ${field} = 1, failed = CASE WHEN ${other} = 1 THEN 0 ELSE failed END
            WHERE low = ? AND high = ? AND ${field} = 0
              AND EXISTS (SELECT 1 FROM mesh_pairs WHERE low = ? AND high = ? AND key = ?
                          AND low_endpoint IS NOT NULL AND high_endpoint IS NOT NULL)
            RETURNING low
          `, low, high, low, high, key).toArray();
          if (ready.length) changed = true;
        } else {
          const field = own.id < peer ? "low_endpoint" : "high_endpoint";
          this.sql.exec(`
            UPDATE mesh_pairs SET ${field} = ?
            WHERE low = ? AND high = ? AND key = ?
              AND (low_endpoint IS NULL OR high_endpoint IS NULL)
              AND ${field} IS NOT ?
          `, endpoint, low, high, key, endpoint);
        }
      }

      if (changed && mode === "ring") this.ring.prune();
      const connected = mode === "ring" && this.sql.exec(`
        SELECT 1 FROM ring_edges WHERE (low = ? OR high = ?) AND low_ready = 1 AND high_ready = 1 LIMIT 1
      `, own.id, own.id).toArray().length !== 0;
      this.sql.exec(
        "UPDATE mesh_members SET expires = ? WHERE id = ?",
        now + (mode === "ring" ? (connected ? ringLeaseMs : ringWaitingLeaseMs) : meshLeaseMs),
        own.id
      );

      const peers = this.sql.exec<Pair>(`
        SELECT m.id AS peer_id, m.fingerprint, p.key,
          CASE WHEN p.low_endpoint IS NOT NULL AND p.high_endpoint IS NOT NULL
               THEN CASE WHEN p.low = ? THEN p.high_endpoint ELSE p.low_endpoint END END AS endpoint,
          CASE WHEN p.low = ? THEN p.low_endpoint ELSE p.high_endpoint END AS own_endpoint
        FROM mesh_pairs p JOIN mesh_members m ON m.id = CASE WHEN p.low = ? THEN p.high ELSE p.low END
        WHERE p.low = ? OR p.high = ? ORDER BY m.id
      `, own.id, own.id, own.id, own.id, own.id).toArray();
      return { status: 200, body: peers.map((peer) =>
        `${peer.peer_id} ${peer.key} ${peer.fingerprint} ${peerCandidates(peer)}`,
      ).join("\n") };
    });
  }

  /** Removes a participant and reconciles the remaining links. */
  leave(token: string, mode: Topology): boolean {
    if (!this.exists() || this.topology() !== mode) return false;
    return this.storage.transactionSync(() => {
      this.ensureIdentities();
      const removed = this.sql.exec("DELETE FROM mesh_members WHERE token = ? RETURNING id", token).toArray();
      if (removed.length && mode === "ring") this.ring.reconcile();
      return removed.length !== 0;
    });
  }

  /** Returns the next participant lease deadline after removing expired records. */
  nextExpiry(now: number): number | null {
    if (!this.exists()) return null;
    this.expire(now, this.topology());
    return this.sql.exec<{ next: number | null }>("SELECT MIN(expires) AS next FROM mesh_members").one().next;
  }
}
