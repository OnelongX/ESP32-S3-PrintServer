FROM node:24-bookworm
WORKDIR /app
COPY server/oneprint-control/admin-auth.js server/oneprint-control/cups-job.js server/oneprint-control/driver-check.js server/oneprint-control/diagnose.js server/oneprint-control/server.js server/oneprint-control/package.json server/oneprint-control/index.html server/oneprint-control/app.js server/oneprint-control/style.css /app/server/oneprint-control/
COPY server/oneprint-api/server.js server/oneprint-api/publish.js /app/server/oneprint-api/
COPY src/ota_public_key.inc src/adapter_public_key.inc /app/src/
USER node
EXPOSE 8080
CMD ["node","/app/server/oneprint-control/server.js"]
