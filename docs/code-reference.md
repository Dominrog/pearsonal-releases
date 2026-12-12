# Pearsonal code reference

Pearsonal is a Windows desktop client for peer-to-peer text, voice, file sharing, and screen sharing. This reference covers the C++ client.

- **Application and settings** manage startup, saved preferences, room history, and updates.
- **Chat and contacts** handle channels, attachments, saved contacts, and direct calls.
- **QUIC transport** establishes peer connections and forwards messages around a room.
- **Voice and media** handle microphone capture, playback, screen capture, and stream encoding.
- **Desktop UI** renders the lobby and room. `ChatWindow` holds the state shared by the UI and networking threads.

With Doxygen available at CMake configure time, run `cmake --build --preset windows --target docs`.
To generate the C++ reference directly, run these commands from the repository root.

```text
cmake -E make_directory docs/generated
doxygen Doxyfile
```

Open `docs/generated/client/index.html` in a browser.

The Cloudflare rendezvous worker has a separate TypeScript reference. From the `worker` directory, run `npm run docs` and open `docs/generated/worker/index.html` from the repository root.

Open `docs/index.html` for links to both references.
