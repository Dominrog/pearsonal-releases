type Edge = {
  low: number;
  high: number;
  wanted: number;
  low_ready: number;
  high_ready: number;
  repair_for: number | null;
};

/** Creates the storage key for a pair of ordered participant IDs. */
function edgeId(low: number, high: number): string {
  return `${low}:${high}`;
}

/** Creates a random token for a peer pairing. */
export function newPairKey(): string {
  return crypto.randomUUID().replaceAll("-", "");
}

export class Ring {
  constructor(private readonly sql: SqlStorage) {}

  /** Updates desired links to reflect the current participant order. */
  reconcile(): void {
    const members = this.sql.exec<{ id: number }>(`
      SELECT m.id FROM mesh_members m
      LEFT JOIN mesh_ring_order r ON r.member_id = m.id
      ORDER BY r.ordinal IS NULL, r.ordinal, m.id
    `).toArray();

    const wanted = new Map<string, [number, number]>();
    const addPair = (first: number, second: number) => {
      const low = Math.min(first, second);
      const high = Math.max(first, second);
      wanted.set(edgeId(low, high), [low, high]);
    };
    for (let i = 1; i < members.length; ++i) {
      addPair(members[i - 1].id, members[i].id);
    }
    if (members.length > 2) {
      addPair(members[0].id, members[members.length - 1].id);
    }

    for (const edge of this.sql.exec<Edge>("SELECT * FROM ring_edges").toArray()) {
      const desired = wanted.delete(edgeId(edge.low, edge.high));
      if (desired && !edge.wanted) {
        this.sql.exec(
          "UPDATE ring_edges SET wanted = 1, repair_for = NULL WHERE low = ? AND high = ?",
          edge.low,
          edge.high
        );
      } else if (!desired && edge.wanted) {
        this.sql.exec("UPDATE ring_edges SET wanted = 0 WHERE low = ? AND high = ?", edge.low, edge.high);
      }
    }
    for (const [low, high] of wanted.values()) {
      this.sql.exec("INSERT INTO mesh_pairs (low, high, key) VALUES (?, ?, ?)", low, high, newPairKey());
      this.sql.exec("INSERT INTO ring_edges (low, high) VALUES (?, ?)", low, high);
    }
    this.prune();
  }

  /** Removes an obsolete peer pairing from storage. */
  private remove(edge: Edge): void {
    this.sql.exec("DELETE FROM mesh_pairs WHERE low = ? AND high = ?", edge.low, edge.high);
  }

  /** Adds a bypass between the neighbors of an unreachable participant. */
  bypassUnreachable(member: number): void {
    const failed = this.sql.exec<Edge>(`
      SELECT * FROM ring_edges WHERE wanted = 1 AND failed = 1 AND (low = ? OR high = ?)
    `, member, member).toArray();
    if (failed.length !== 2) return;
    const [first, second] = failed.map((edge) => edge.low === member ? edge.high : edge.low);
    const low = Math.min(first, second);
    const high = Math.max(first, second);
    this.sql.exec("INSERT OR IGNORE INTO mesh_pairs (low, high, key) VALUES (?, ?, ?)", low, high, newPairKey());
    this.sql.exec("INSERT OR IGNORE INTO ring_edges (low, high, wanted) VALUES (?, ?, 0)", low, high);
    this.sql.exec("UPDATE ring_edges SET repair_for = ? WHERE low = ? AND high = ? AND wanted = 0",
                  member, low, high);
  }

  /** Removes obsolete links only when the replacement topology permits it. */
  prune(): void {
    const obsolete = this.sql.exec<Edge>("SELECT * FROM ring_edges WHERE wanted = 0").toArray();
    if (!obsolete.length) return;

    // Keep an old, working edge until a working path through other edges replaces it.
    const parent = new Map<number, number>();
    const root = (id: number) => {
      let next = parent.get(id);
      while (next !== undefined) {
        const grandparent = parent.get(next);
        if (grandparent !== undefined) parent.set(id, grandparent);
        id = next;
        next = grandparent;
      }
      return id;
    };
    const connect = (edge: Edge) => {
      const left = root(edge.low);
      const right = root(edge.high);
      if (left === right) return false;
      parent.set(right, left);
      return true;
    };
    for (const edge of this.sql.exec<Edge>(
      "SELECT * FROM ring_edges WHERE wanted = 1 AND low_ready = 1 AND high_ready = 1",
    ).toArray()) connect(edge);
    for (const edge of obsolete) {
      const needsReplacement = this.sql.exec(`
        SELECT 1 FROM ring_edges
        WHERE wanted = 1 AND (low_ready = 0 OR high_ready = 0)
          AND (low IN (?, ?) OR high IN (?, ?)) LIMIT 1
      `, edge.low, edge.high, edge.low, edge.high).toArray().length !== 0;
      const needsBypass = edge.repair_for !== null && this.sql.exec(`
        SELECT 1 FROM ring_edges
        WHERE wanted = 1 AND (low_ready = 0 OR high_ready = 0) AND (low = ? OR high = ?) LIMIT 1
      `, edge.repair_for, edge.repair_for).toArray().length !== 0;
      if (edge.low_ready && edge.high_ready) {
        if (!connect(edge) && !needsReplacement && !needsBypass) this.remove(edge);
      } else if (!needsBypass) {
        const attempted = this.sql.exec(`
          SELECT 1 FROM mesh_pairs WHERE low = ? AND high = ?
            AND low_endpoint IS NOT NULL AND high_endpoint IS NOT NULL
        `, edge.low, edge.high).toArray().length !== 0;
        if (!needsReplacement || !attempted) this.remove(edge);
      }
    }
  }
}
