# Pearsonal

Pearsonal is a free Windows app for text chat, voice calls, file sharing, and screen sharing.

## Get started

1. Open a Windows release of `Pearsonal.exe` or [build it locally](#build-on-windows).
2. To use rooms, enter a tracker HTTPS address in **Settings → Connections**. Use **Test connection**, then **Apply**. Use a tracker operated by someone you trust or [run your own](#self-host-a-room-tracker).
3. Enter a username. Leave **Room code** blank, enter a password, and click **Create room**.
4. Share the tracker address, room code, and password with friends. They configure the same tracker, then enter the code and password and click **Join room**.

For a direct chat, exchange invite codes under **Contacts**, add each other, and click the contact to call. Use **Invite** in the chat to bring in another contact. Pearsonal saves your chat history on this device.

## Peer-to-peer connections

**Rooms.** The **tracker** checks room passwords and tells each app which neighbors to connect to. Chat, voice, files, and screen shares travel between the apps over encrypted QUIC links.

![Four users connected in a ring by encrypted QUIC links. The tracker helps each user find their neighbors.](assets/room-connections.svg)

In a group, each app passes messages to its neighbors in both directions. Each app shows a message once, even if it arrives from both sides. When someone joins or leaves, the tracker helps the apps reconnect to the right neighbors.

**Contacts.** Invite codes let peers find each other without the tracker. When someone accepts an invitation, they open a direct QUIC connection to the person who invited them. In a group chat, connected peers forward messages to the rest of the group.

## Self-host a room tracker

You need only the [`worker/` directory](worker), a server with Docker and Docker Compose, and a DNS name such as `tracker.example.com` pointing to it. Allow inbound TCP ports 80 and 443 so Caddy can issue a certificate and serve HTTPS. This setup expects Caddy to be the public entry point.

1. Copy the `worker/` directory to the server and open it in a terminal.
2. Create `worker/.env` with your own hostname, without `https://`:

   ```dotenv
   TRACKER_HOST=tracker.example.com
   ```

3. Run these commands from `worker/`:

   ```sh
   docker compose up -d --build
   curl -fsS https://tracker.example.com/health
   ```

   A working tracker responds with `{"ready":true}`. If setup fails, check `docker compose logs tracker proxy` and verify the DNS record and firewall.

4. Enter `https://tracker.example.com` in Pearsonal under **Settings → Connections** and apply it. Everyone joining the same room needs the same URL. On older builds with a **Use a custom tracker** checkbox, enable it first.

Compose builds the tracker locally on the official `cloudflare/workerd` image. Caddy handles HTTPS and passes the client IP to the tracker for peer discovery and request limits. The `tracker-data` Docker volume holds the room databases across container restarts and rebuilds. Back it up to preserve room data. Run `docker compose up -d --build` after updating the tracker files. Rooms on another tracker must be created again on the new one. [workerd container documentation](https://github.com/cloudflare/workerd/tree/main/docker)

## Build on Windows

Install Visual Studio 2022 with **Desktop development with C++**, CMake 3.25 or later, and Ninja. The build was tested with MSVC 14.44. Run these commands from the **x64 Native Tools Command Prompt** in this repository.

```bat
cmake --preset windows
cmake --build --preset windows
build\Pearsonal.exe
```

For your own release builds, set the GitHub Actions variable `PEARSONAL_RELEASE_REPOSITORY` to your download repository in `owner/name` form and supply the `PEARSONAL_RELEASE_TOKEN` secret. Local builds can set the same repository with `-DPEARSONAL_RELEASE_REPOSITORY=owner/name`. Automatic updates require that setting.

## Licenses

Pearsonal source code and releases from v0.3.0 are available under the [MIT License](LICENSE). Included libraries and assets have their own licenses. [Third-party notices](THIRD-PARTY-NOTICES.md)
