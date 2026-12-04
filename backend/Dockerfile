FROM golang:1.22-alpine AS builder

WORKDIR /src

# 构建上下文为 backend/，先拷贝依赖描述文件以复用缓存。
COPY go.mod go.sum ./
RUN go mod download

ARG VERSION=dev
ARG REVISION=unknown

COPY . .
RUN CGO_ENABLED=0 go build -trimpath \
    -ldflags "-X dibao/backend/internal/buildinfo.Version=${VERSION} -X dibao/backend/internal/buildinfo.Revision=${REVISION}" \
    -o /out/server ./cmd/server

FROM alpine:latest

RUN apk add --no-cache ca-certificates

WORKDIR /app
COPY --from=builder /out/server /usr/local/bin/dibao

EXPOSE 8088

ENTRYPOINT ["/usr/local/bin/dibao"]
CMD ["--config", "/app/config.yaml", "--image-dir", "/app/data/images"]
