FROM node:24-alpine AS build
WORKDIR /src
COPY src/ ./src/
RUN npm exec --yes --package=esbuild@0.27.3 -- esbuild src/index.ts \
    --bundle --format=esm --platform=neutral --external:cloudflare:workers --outfile=/out/index.js

FROM docker.io/cloudflare/workerd:1.20261210.1
COPY --from=build /out/index.js /app/index.js
COPY self-host/wrangler.json /app/wrangler.json
