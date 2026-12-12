import { DurableObject } from "cloudflare:workers";
import { Mesh, meshLeaseMs, ringWaitingLeaseMs, type PairUpdate, type Topology } from "./mesh";

type Credentials = { salt: ArrayBuffer; hash: ArrayBuffer };
type Member = { seat: number; token: string; endpoint: string; paired: number };
const waitingLeaseMs = 35_000;
const pairedLeaseMs = 90_000;
const idleRoomMs = 30 * 24 * 60 * 60 * 1000;
const idleDeadlineKey = "room-idle-deadline";

/** Hashes UTF-8 text with SHA-256. */
async function digestText(value: string): Promise<ArrayBuffer> {
  return crypto.subtle.digest("SHA-256", new TextEncoder().encode(value));
}

/** Derives a shared pairing token from two participant tokens. */
async function punchKey(first: string, second: string): Promise<string> {
  const digest = await digestText([first, second].sort().join(":"));
  return Array.from(new Uint8Array(digest, 0, 16), (byte) => byte.toString(16).padStart(2, "0")).join("");
}

/** Derives the stored room credential with salted PBKDF2. */
async function passwordHash(password: string, salt: ArrayBuffer): Promise<ArrayBuffer> {
  const key = await crypto.subtle.importKey(
    "raw", new TextEncoder().encode(password), "PBKDF2", false, ["deriveBits"],
  );
  return crypto.subtle.deriveBits(
    { name: "PBKDF2", hash: "SHA-256", salt, iterations: 100_000 }, key, 256,
  );
}

export class Room extends DurableObject {
  private get mesh() {
    return new Mesh(this.ctx.storage);
  }

  private get sql() {
    return this.ctx.storage.sql;
  }

  /** Checks whether the Durable Object contains a room. */
  private exists(): boolean {
    return this.sql.exec("SELECT 1 FROM sqlite_schema WHERE name = 'credentials'").toArray().length === 1;
  }

  /** Removes expired members of the legacy two-person room. */
  private expireMembers(now: number): void {
    const pair = this.sql.exec<{ count: number; expires: number | null }>(
      "SELECT COUNT(*) AS count, MIN(expires) AS expires FROM members WHERE paired = 1",
    ).one();
    if (pair.count === 1 || (pair.expires !== null && pair.expires <= now)) {
      this.sql.exec("DELETE FROM members WHERE paired = 1");
    }
    this.sql.exec("DELETE FROM members WHERE expires <= ?", now);
  }

  /** Returns the earliest lease across the current and legacy topologies. */
  private nextMemberExpiry(now: number): number | null {
    this.expireMembers(now);
    const legacy = this.sql.exec<{ next: number | null }>("SELECT MIN(expires) AS next FROM members").one().next;
    const next = Math.min(legacy ?? Infinity, this.mesh.nextExpiry(now) ?? Infinity);
    return next === Infinity ? null : next;
  }

  /** Sets an earlier lease alarm when needed. */
  private async scheduleMemberAlarm(next: number): Promise<void> {
    const current = await this.ctx.storage.getAlarm();
    if (current === null || next < current) await this.ctx.storage.setAlarm(next);
  }

  /** Clears the idle deletion deadline and schedules the new lease. */
  private async memberJoined(expires: number): Promise<void> {
    this.ctx.storage.kv.delete(idleDeadlineKey);
    await this.scheduleMemberAlarm(expires);
  }

  /** Schedules lease expiry or deletion after the idle period. */
  private async refreshRoomAlarm(now: number): Promise<void> {
    const storage = this.ctx.storage;
    const next = this.nextMemberExpiry(now);
    const idleDeadline = storage.kv.get<number>(idleDeadlineKey);
    if (next !== null) {
      if (idleDeadline !== undefined) storage.kv.delete(idleDeadlineKey);
      await this.scheduleMemberAlarm(next);
      return;
    }
    if (idleDeadline === undefined) {
      const deadline = now + idleRoomMs;
      storage.kv.put(idleDeadlineKey, deadline);
      await storage.setAlarm(deadline);
    } else if (idleDeadline <= now) {
      await storage.deleteAll();
    } else {
      await storage.setAlarm(idleDeadline);
    }
  }

  /** Checks that the Durable Object can access its SQL store. */
  isReady(): boolean {
    return this.sql.exec<{ ready: number }>("SELECT 1 AS ready").one().ready === 1;
  }

  participantCount(): number {
    if (!this.exists()) return 0;
    const now = Date.now();
    return this.mesh.participantCount(now) + this.sql.exec<{ count: number }>(
      "SELECT COUNT(*) AS count FROM members WHERE expires > ?", now
    ).one().count;
  }

  /** Creates a room with a salted password hash if the room does not already exist. */
  async create(password: string): Promise<boolean> {
    const salt = crypto.getRandomValues(new Uint8Array(16)).buffer;
    const hash = await passwordHash(password, salt);
    this.sql.exec(`
      CREATE TABLE IF NOT EXISTS credentials (
        id INTEGER PRIMARY KEY CHECK (id = 1),
        salt BLOB NOT NULL,
        hash BLOB NOT NULL
      );
      CREATE TABLE IF NOT EXISTS members (
        seat INTEGER PRIMARY KEY CHECK (seat IN (1, 2)),
        token TEXT NOT NULL UNIQUE,
        endpoint TEXT NOT NULL,
        paired INTEGER NOT NULL,
        expires INTEGER NOT NULL
      );
    `);
    const inserted = this.sql.exec(
      "INSERT OR IGNORE INTO credentials VALUES (1, ?, ?) RETURNING id", salt, hash,
    ).toArray().length === 1;
    if (inserted) await this.refreshRoomAlarm(Date.now());
    return inserted;
  }

  /** Checks the room password and returns the matching salt on success. */
  private async authenticate(password: string): Promise<ArrayBuffer | null> {
    if (!this.exists()) return null;
    const stored = this.sql.exec<Credentials>("SELECT salt, hash FROM credentials WHERE id = 1").toArray()[0];
    if (!stored) return null;
    const valid = crypto.subtle.timingSafeEqual(stored.hash, await passwordHash(password, stored.salt));
    return valid ? stored.salt : null;
  }

  /** Confirms that the credentials still exist after asynchronous hashing. */
  private hasCredentials(salt: ArrayBuffer | null): boolean {
    // The alarm can delete the room while password hashing yields.
    return salt !== null && this.exists() &&
      this.sql.exec("SELECT 1 FROM credentials WHERE id = 1 AND salt = ?", salt).toArray().length === 1;
  }

  /** Deletes an idle room once its deadline has passed. */
  private deleteExpiredRoom(now: number): Promise<void> | undefined {
    const deadline = this.ctx.storage.kv.get<number>(idleDeadlineKey);
    if (deadline !== undefined && deadline <= now && this.nextMemberExpiry(now) === null) {
      return this.ctx.storage.deleteAll();
    }
  }

  /** Authenticates and joins the legacy two-person room. */
  async join(password: string, endpoint: string, resume?: string) {
    const resumeHash = resume ? await digestText(resume) : null;
    const salt = await this.authenticate(password);
    const now = Date.now();
    if (!this.hasCredentials(salt)) return { status: 401, body: "invalid_credentials" };
    const expired = this.deleteExpiredRoom(now);
    if (expired) {
      await expired;
      return { status: 401, body: "invalid_credentials" };
    }
    const token = crypto.randomUUID();
    const status = this.ctx.storage.transactionSync(() => {
      if (this.mesh.hasMembers(now)) return 409;
      this.expireMembers(now);

      let previous: Pick<Member, "seat" | "paired"> | undefined;
      if (resumeHash) {
        // Keep the original table schema usable by older deployments.
        this.sql.exec(`
          CREATE TABLE IF NOT EXISTS member_resumptions (
            token TEXT PRIMARY KEY REFERENCES members(token) ON DELETE CASCADE,
            digest BLOB NOT NULL UNIQUE
          )
        `);
        previous = this.sql.exec<Pick<Member, "seat" | "paired">>(
          "SELECT members.seat, members.paired FROM members JOIN member_resumptions USING (token) WHERE digest = ?",
          resumeHash,
        ).toArray()[0];
      }

      if (previous?.paired) {
        // The old QUIC connection requires two new sessions and fresh UDP data.
        this.sql.exec("DELETE FROM members WHERE paired = 1");
      } else if (previous) {
        this.sql.exec("DELETE FROM members WHERE seat = ?", previous.seat);
      }

      const other = this.sql.exec<Pick<Member, "seat" | "paired">>(
        "SELECT seat, paired FROM members",
      ).toArray()[0];
      if (other?.paired) {
        return 409;
      }
      const seat = previous?.seat ?? (other?.seat === 1 ? 2 : 1);
      this.sql.exec(
        "INSERT INTO members VALUES (?, ?, ?, ?, ?)",
        seat,
        token,
        endpoint,
        other ? 1 : 0,
        now + waitingLeaseMs
      );
      if (other) {
        this.sql.exec("UPDATE members SET paired = 1 WHERE seat = ?", other.seat);
      }
      if (resumeHash) {
        this.sql.exec("INSERT INTO member_resumptions (token, digest) VALUES (?, ?)", token, resumeHash);
      }
      return previous ? 200 : 201;
    });
    if (status === 409) {
      return { status: 409, body: "room_busy" };
    }
    await this.memberJoined(now + waitingLeaseMs);
    return { status, body: token };
  }

  /** Authenticates and joins or resumes a member of the requested topology. */
  async meshJoin(password: string, fingerprint: string, resume?: string, mode: Topology = "mesh") {
    const resumeHash = resume ? await digestText(resume) : null;
    const salt = await this.authenticate(password);
    const now = Date.now();
    if (!this.hasCredentials(salt)) return { status: 401, body: "invalid_credentials" };
    const expired = this.deleteExpiredRoom(now);
    if (expired) {
      await expired;
      return { status: 401, body: "invalid_credentials" };
    }
    this.expireMembers(now);
    if (this.sql.exec("SELECT 1 FROM members LIMIT 1").toArray().length) {
      return { status: 409, body: "legacy_active" };
    }
    const result = this.mesh.join(fingerprint, resumeHash, now, mode);
    if (result.status === 200 || result.status === 201) {
      await this.memberJoined(now + (mode === "ring" ? ringWaitingLeaseMs : meshLeaseMs));
    }
    return result;
  }

  /** Updates the member's endpoints and returns its current peer roster. */
  meshSync(token: string, updates: PairUpdate[], mode: Topology = "mesh") {
    return this.mesh.sync(token, updates, Date.now(), mode);
  }

  /** Removes a member from the requested topology. */
  async meshLeave(token: string, mode: Topology = "mesh"): Promise<void> {
    if (this.mesh.leave(token, mode)) await this.refreshRoomAlarm(Date.now());
  }

  /** Refreshes a legacy member's endpoint and returns its peer when paired. */
  async poll(token: string, endpoint: string) {
    if (!this.exists()) {
      return { status: 410, body: "session_expired" };
    }
    const now = Date.now();
    this.expireMembers(now);
    const member = this.sql.exec<Member>(
      "SELECT seat, endpoint, paired FROM members WHERE token = ?", token,
    ).toArray()[0];
    if (!member) {
      return { status: 410, body: "session_expired" };
    }
    const peer = this.sql.exec<Member>(
      "SELECT seat, token, endpoint, paired FROM members WHERE seat != ?", member.seat,
    ).toArray()[0];
    this.sql.exec(
      "UPDATE members SET expires = ?, endpoint = ? WHERE token = ?",
      now + (member.paired ? pairedLeaseMs : waitingLeaseMs),
      !member.paired && endpoint ? endpoint : member.endpoint, token,
    );
    if (!peer) {
      return { status: 200, body: "waiting" };
    }
    const role = member.seat === 1 ? "listen" : "connect";
    const address = peer.endpoint.replace(/ v2$/, "");
    if (member.endpoint.endsWith(" v2") && peer.endpoint.endsWith(" v2")) {
      return { status: 200, body: `${role} ${address} ${await punchKey(token, peer.token)}` };
    }
    return { status: 200, body: `${role} ${address}` };
  }

  /** Removes a member from the legacy room and refreshes the alarm. */
  async leave(token: string): Promise<void> {
    if (!this.exists()) return;
    const removed = this.ctx.storage.transactionSync(() => {
      const departed = this.sql.exec<Pick<Member, "paired">>(
        "SELECT paired FROM members WHERE token = ?", token,
      ).toArray()[0];
      if (!departed) return false;
      if (departed.paired) this.sql.exec("DELETE FROM members WHERE paired = 1");
      else this.sql.exec("DELETE FROM members WHERE token = ?", token);
      return true;
    });
    if (removed) await this.refreshRoomAlarm(Date.now());
  }

  /** Expires leases and removes the room when its idle deadline passes. */
  async alarm(): Promise<void> {
    if (this.exists()) await this.refreshRoomAlarm(Date.now());
  }
}
