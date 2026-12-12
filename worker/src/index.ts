import { Room } from "./room";
import type { PairUpdate } from "./mesh";

export { Room };

type Env = {
  ROOMS: DurableObjectNamespace<Room>;
  ROOM_AUTH_LIMIT: RateLimit;
  ROOM_COUNT_LIMIT: RateLimit;
};

/** Returns a plain-text response that intermediaries should not cache. */
function reply(body: string, status = 200): Response {
  return new Response(body, {
    status,
    headers: { "Content-Type": "text/plain; charset=utf-8", "Cache-Control": "no-store" },
  });
}

/** Reads the request body up to its byte limit. */
async function readBody(request: Request, limit: number): Promise<string | null> {
  const reader = request.body?.getReader();
  if (!reader) {
    return "";
  }
  const bytes = new Uint8Array(limit);
  let length = 0;
  for (;;) {
    const chunk = await reader.read();
    if (chunk.done) {
      return new TextDecoder().decode(bytes.subarray(0, length));
    }
    if (length + chunk.value.length > bytes.length) {
      await reader.cancel();
      return null;
    }
    bytes.set(chunk.value, length);
    length += chunk.value.length;
  }
}

/** Validates an IPv4 candidate and checks its public or local address class. */
function isAddress(value: string, local = false): boolean {
  const fields = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3}) ([1-9]\d{0,4})$/.exec(value);
  if (!fields) {
    return false;
  }
  const [a, b, c, d, port] = fields.slice(1).map(Number);
  if ([a, b, c, d].some((octet) => octet > 255) || port > 65535) return false;
  const privateAddress = a === 10 || (a === 169 && b === 254) || (a === 192 && b === 168)
    || (a === 172 && b >= 16 && b <= 31);
  return local ? privateAddress : a > 0 && a < 224 && a !== 127 && !privateAddress
    && !(a === 100 && b >= 64 && b <= 127);
}

/** Validates the endpoint and fingerprint used by older clients. */
function isEndpoint(value: string): boolean {
  const fields = /^(\S+ \S+) [a-fA-F0-9]{40}(?: v2)?$/.exec(value);
  return fields !== null && isAddress(fields[1]);
}

/** Normalizes the request address for comparing peer networks. */
function ingressNetwork(ip: string): string {
  if (isAddress(ip + " 1")) return ip;
  if (!ip.includes(":") || !/^[a-f0-9:]+$/i.test(ip)) return "-";
  const [before, after, extra] = ip.split("::");
  if (extra !== undefined) return "-";
  const left = before ? before.split(":") : [];
  const right = after ? after.split(":") : [];
  const omitted = 8 - left.length - right.length;
  if (omitted < 0 || (after === undefined ? omitted !== 0 : omitted === 0)
      || [...left, ...right].some((part) => !/^[a-f0-9]{1,4}$/i.test(part))) return "-";
  return [...left, ...Array<string>(omitted).fill("0"), ...right].slice(0, 4)
    .map((part) => part.toLowerCase().padStart(4, "0")).join(":");
}

/** Validates a global IPv6 candidate and its UDP port. */
function isIpv6Address(host: string, port: string): boolean {
  if (!/^[23][a-f0-9]{3}:[a-f0-9:]*$/i.test(host) || !/^[1-9]\d{0,4}$/.test(port) || Number(port) > 65535) {
    return false;
  }
  try {
    new URL(`http://[${host}]/`);
    return true;
  } catch {
    return false;
  }
}

/** Parses retry markers and endpoint updates for the room tracker. */
function parseUpdates(body: string, ring: boolean, source: string): PairUpdate[] | null {
  if (!body) return [];
  const lines = body.split("\n");
  if (!ring && lines.length > 7) return null;
  const updates: PairUpdate[] = [];
  for (const line of lines) {
    const fields = /^([1-9]\d*) ([a-f0-9]{32}) (.+)$/.exec(line);
    if (!fields) return null;
    const peer = Number(fields[1]);
    const endpoint = fields[3];
    if (!Number.isSafeInteger(peer)) return null;
    if (endpoint === "retry" || (ring && endpoint === "ready") || isAddress(endpoint)) {
      updates.push({ peer, key: fields[2], endpoint });
      continue;
    }
    const candidates = /^(\S+ \S+) (\S+ \S+)(?: v6 (\S+) (\S+))?$/.exec(endpoint);
    if (!ring || !candidates || (!isAddress(candidates[1]) && candidates[1] !== "- 0")
        || (!isAddress(candidates[2], true) && candidates[2] !== "- 0")) return null;
    const base = `${candidates[1]} ${candidates[2]} ${ingressNetwork(source)}`;
    const host = candidates[3];
    const port = candidates[4];
    if (host !== undefined) {
      if (!isIpv6Address(host, port)) return null;
      updates.push({ peer, key: fields[2], endpoint: `${base} v6 ${host} ${port}` });
    } else {
      if (candidates[2] === "- 0") return null;
      updates.push({ peer, key: fields[2], endpoint: base });
    }
  }
  return updates;
}

/** Adapts roster entries for older worker revisions during rollout. */
function stripLegacyCandidates(roster: string): string {
  // An active Room may still run the previous code briefly after a rollout.
  return roster.split("\n").map((line) => {
    const fields = line.split(" ");
    if (fields.length !== 8 || fields[5] === "v6") return line;
    return fields.slice(0, fields[3] === "-" ? 4 : 5).join(" ");
  }).join("\n");
}

/** Checks the length and characters of a room password. */
function isPassword(value: string): boolean {
  return value.trim().length > 0 && value.length <= 256 && !/[\r\n\0]/.test(value);
}

export default {
  /** Validates rendezvous requests and routes them to the room's Durable Object. */
  async fetch(request: Request, env: Env): Promise<Response> {
    const { pathname } = new URL(request.url);
    if (request.method === "POST" && pathname === "/room-counts") {
      const ip = request.headers.get("CF-Connecting-IP") ?? "local";
      if (!(await env.ROOM_COUNT_LIMIT.limit({ key: ip })).success) {
        return reply("rate_limited", 429);
      }
      const body = await readBody(request, 312);
      const codes = body?.split("\n") ?? [];
      if (!codes.length || codes.length > 24 || codes.some((code) => !/^[0-9A-F]{12}$/.test(code))) {
        return reply("invalid_room_codes", 400);
      }
      const counts = await Promise.all(codes.map(async (code) => {
        const count = await env.ROOMS.getByName(code).participantCount();
        return `${code} ${count}`;
      }));
      return reply(counts.join("\n"));
    }
    if (request.method === "GET" && pathname === "/health") {
      const ready = await env.ROOMS.getByName("health").isReady();
      return Response.json({ ready }, { status: ready ? 200 : 503 });
    }

    const match =
      /^\/rooms\/([a-fA-F0-9]{12})\/(join|poll|leave|(?:mesh|ring)-(?:join|sync|leave))$/.exec(pathname);
    const create = pathname === "/rooms";
    if (!create && !match) {
      return reply("not_found", 404);
    }
    if (request.method !== "POST") {
      return reply("method_not_allowed", 405);
    }

    const action = match?.[2];
    const ring = action?.startsWith("ring-") ?? false;
    const mode = ring ? "ring" : "mesh";
    const groupedJoin = action === "mesh-join" || action === "ring-join";
    if (create || action === "join" || groupedJoin) {
      const ip = request.headers.get("CF-Connecting-IP") ?? "local";
      if (!(await env.ROOM_AUTH_LIMIT.limit({ key: ip })).success) {
        return reply("rate_limited", 429);
      }
    }

    const body = await readBody(
      request,
      action === "ring-sync" ? 16_384 : action === "mesh-sync" ? 1024 : 512
    );
    if (body === null) {
      return reply("request_too_large", 413);
    }

    if (create) {
      if (!isPassword(body)) {
        return reply("invalid_password", 400);
      }
      for (let attempt = 0; attempt < 3; attempt++) {
        const code = crypto.randomUUID().slice(24).toUpperCase();
        if (await env.ROOMS.getByName(code).create(body)) {
          return reply(code, 201);
        }
      }
      return reply("try_again", 503);
    }

    const room = env.ROOMS.getByName(match![1].toUpperCase());
    if (action === "join" || groupedJoin) {
      const separator = body.indexOf("\n");
      const endpoint = body.slice(0, separator);
      const password = body.slice(separator + 1);
      const validEndpoint = groupedJoin ? /^[a-fA-F0-9]{40}$/.test(endpoint) : isEndpoint(endpoint);
      if (separator < 0 || !validEndpoint || !isPassword(password)) {
        return reply("invalid_join", 400);
      }

      const authorization = request.headers.get("Authorization");
      const resume = /^Bearer ([a-f0-9]{64})$/.exec(authorization ?? "")?.[1];
      if (authorization && !resume) {
        return reply("invalid_resume", 400);
      }
      const result = groupedJoin
        ? await room.meshJoin(password, endpoint, resume, mode)
        : await room.join(password, endpoint, resume);
      return reply(result.body, result.status);
    }

    const token = /^Bearer ([a-f0-9-]{36})$/.exec(request.headers.get("Authorization") ?? "")?.[1];
    if (!token) {
      return reply("invalid_session", 401);
    }
    if (action === "leave") {
      await room.leave(token);
      return new Response(null, { status: 204 });
    }
    if (action === "mesh-leave" || action === "ring-leave") {
      await room.meshLeave(token, mode);
      return new Response(null, { status: 204 });
    }
    if (action === "mesh-sync" || action === "ring-sync") {
      const updates = parseUpdates(body, ring, request.headers.get("CF-Connecting-IP") ?? "");
      if (!updates) return reply("invalid_endpoint", 400);
      const result = await room.meshSync(token, updates, mode);
      return reply(
        ring && result.status === 200 ? stripLegacyCandidates(result.body) : result.body,
        result.status
      );
    }
    if (body && !isEndpoint(body)) {
      return reply("invalid_endpoint", 400);
    }
    const result = await room.poll(token, body);
    // An already active Room can still run the old code briefly after deployment.
    return reply(result.body.replace(/ v2$/, ""), result.status);
  },
} satisfies ExportedHandler<Env>;
