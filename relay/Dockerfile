FROM node:22-bookworm-slim
WORKDIR /app
RUN apt-get update && apt-get install -y --no-install-recommends fonts-wqy-microhei \
    && rm -rf /var/lib/apt/lists/*
COPY package.json package-lock.json ./
RUN npm ci --omit=dev --ignore-scripts && npm cache clean --force
COPY server.mjs index.html ./
COPY dist/ ./dist/
USER node
ENV BIND=0.0.0.0 PORT=8080
EXPOSE 8080
CMD ["node", "server.mjs"]
