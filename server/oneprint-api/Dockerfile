FROM node:24-bookworm
WORKDIR /app
ENV NODE_ENV=production PORT=8080 DATA_DIR=/data PUBLIC_ORIGIN=https://oneprint.cloud
COPY package.json ./
COPY server.js ./
USER node
EXPOSE 8080
CMD ["node", "server.js"]

