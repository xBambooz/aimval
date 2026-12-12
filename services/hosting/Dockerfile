FROM node:24-bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends curl ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /opt/aimval
COPY . .
RUN chmod 755 start.sh aimval_server && mkdir /state && chown node:node /state
ENV AIMVAL_STATE=/state
VOLUME /state
USER node
EXPOSE 7000/udp
HEALTHCHECK --interval=30s --timeout=5s CMD node -e "process.kill(Number(require('fs').readFileSync('/state/manager.pid')),0)"
ENTRYPOINT ["sh","start.sh"]
