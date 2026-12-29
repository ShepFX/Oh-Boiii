FROM golang:1.27-alpine AS build
WORKDIR /src
COPY go.mod *.go ./
RUN CGO_ENABLED=0 go build -trimpath -ldflags="-s -w" -o /list-server .
RUN mkdir /data

FROM scratch
COPY --from=build /list-server /list-server
COPY --from=build --chown=65534:65534 /data /data
USER 65534:65534
EXPOSE 20810/udp
HEALTHCHECK --interval=1m --timeout=5s --retries=3 CMD ["/list-server", "-check"]
ENTRYPOINT ["/list-server"]
