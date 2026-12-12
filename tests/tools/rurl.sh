#!/bin/sh
# rivr - loopback HTTP/1.1, HTTP/2, FTP, and TFTP test driver for tests/tools/rurl.rv
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
d=$1
mkdir -p "$d/ftp" "$d/tftp" || exit 1
export LC_ALL=C

cat <<'EOF' > "$d/srv.c"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void send_all(int fd, const char *s, size_t n) {
    while (n > 0) {
        ssize_t r = write(fd, s, n);
        if (r <= 0) break;
        s += r;
        n -= (size_t)r;
    }
}

int main(int argc, char **argv) {
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) return 1;
    if (listen(lfd, 16) < 0) return 1;
    socklen_t alen = sizeof(addr);
    if (getsockname(lfd, (struct sockaddr *)&addr, &alen) < 0) return 1;
    FILE *pf = fopen(argv[1], "w");
    if (!pf) return 1;
    fprintf(pf, "%d\n", ntohs(addr.sin_port));
    fclose(pf);

    for (;;) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) break;
        char req[4096];
        size_t len = 0;
        char *hdr_end = NULL;
        while (len + 1 < sizeof(req)) {
            ssize_t r = read(cfd, req + len, sizeof(req) - 1 - len);
            if (r <= 0) break;
            len += (size_t)r;
            req[len] = 0;
            hdr_end = strstr(req, "\r\n\r\n");
            if (hdr_end) break;
        }
        if (!hdr_end) { close(cfd); continue; }
        size_t hdr_len = (size_t)(hdr_end - req) + 4;
        long cl = 0;
        char *clp = strstr(req, "Content-Length:");
        if (clp && clp < hdr_end) cl = strtol(clp + 15, NULL, 10);
        while (len < hdr_len + (size_t)cl && len + 1 < sizeof(req)) {
            ssize_t r = read(cfd, req + len, sizeof(req) - 1 - len);
            if (r <= 0) break;
            len += (size_t)r;
            req[len] = 0;
        }
        char method[16] = {0}, path[256] = {0};
        sscanf(req, "%15s %255s", method, path);
        char resp[2048];
        int rlen = 0;
        if (strcmp(path, "/hello") == 0) {
            if (strcmp(method, "HEAD") == 0)
                rlen = snprintf(resp, sizeof(resp),
                    "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 12\r\nConnection: close\r\n\r\n");
            else
                rlen = snprintf(resp, sizeof(resp),
                    "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 12\r\nConnection: close\r\n\r\nhello world\n");
        } else if (strcmp(path, "/chunked") == 0) {
            rlen = snprintf(resp, sizeof(resp),
                "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n5\r\nhello\r\n7\r\n chunk\n\r\n0\r\n\r\n");
        } else if (strcmp(path, "/eof") == 0) {
            rlen = snprintf(resp, sizeof(resp),
                "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\neof body\n");
        } else if (strcmp(path, "/echo") == 0) {
            char xval[128] = "none";
            char *xp = strstr(req, "X-Test:");
            if (xp && xp < hdr_end) {
                xp += 7;
                while (*xp == ' ') xp++;
                size_t i = 0;
                while (xp[i] && xp[i] != '\r' && xp[i] != '\n' && i + 1 < sizeof(xval)) {
                    xval[i] = xp[i];
                    i++;
                }
                xval[i] = 0;
            }
            char body[512];
            int blen = snprintf(body, sizeof(body), "method=%s x-test=%s body=%s\n", method, xval, req + hdr_len);
            rlen = snprintf(resp, sizeof(resp),
                "HTTP/1.1 200 OK\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s", blen, body);
        } else if (strcmp(path, "/redir") == 0) {
            rlen = snprintf(resp, sizeof(resp),
                "HTTP/1.1 302 Found\r\nLocation: /hello\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else if (strcmp(path, "/gzip") == 0 && argc > 2) {
            if (strstr(req, "Accept-Encoding: gzip") != NULL) {
                FILE *gf = fopen(argv[2], "rb");
                unsigned char gbuf[1024];
                size_t gn = gf ? fread(gbuf, 1, sizeof(gbuf), gf) : 0;
                if (gf) fclose(gf);
                rlen = snprintf(resp, sizeof(resp),
                    "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", gn);
                send_all(cfd, resp, (size_t)rlen);
                send_all(cfd, (const char *)gbuf, gn);
                close(cfd);
                continue;
            }
            rlen = snprintf(resp, sizeof(resp),
                "HTTP/1.1 200 OK\r\nContent-Length: 6\r\nConnection: close\r\n\r\nplain\n");
        } else if (strcmp(path, "/range") == 0) {
            const char *full = "0123456789abcdef\n";
            size_t flen = strlen(full);
            char *rp = strstr(req, "Range: bytes=");
            if (rp && rp < hdr_end) {
                long off = strtol(rp + 13, NULL, 10);
                if (off < 0) off = 0;
                if ((size_t)off < flen) {
                    size_t rem = flen - (size_t)off;
                    rlen = snprintf(resp, sizeof(resp),
                        "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %ld-%zu/%zu\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                        off, flen - 1, flen, rem, full + off);
                } else {
                    rlen = snprintf(resp, sizeof(resp),
                        "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                }
            } else {
                rlen = snprintf(resp, sizeof(resp),
                    "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", flen, full);
            }
        } else {
            rlen = snprintf(resp, sizeof(resp),
                "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nnot found");
        }
        send_all(cfd, resp, (size_t)rlen);
        close(cfd);
    }
    return 0;
}
EOF

cat <<'EOF' > "$d/ftpsrv.c"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static void send_str(int fd, const char *s) {
    size_t n = strlen(s);
    while (n > 0) {
        ssize_t r = write(fd, s, n);
        if (r <= 0) break;
        s += r;
        n -= (size_t)r;
    }
}

static int read_line(int fd, char *buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char c;
        ssize_t r = read(fd, &c, 1);
        if (r <= 0) return n > 0 ? (int)n : -1;
        if (c == '\n') break;
        if (c != '\r') buf[n++] = c;
    }
    buf[n] = 0;
    return (int)n;
}

int main(int argc, char **argv) {
    const char *root = argv[2];
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) return 1;
    if (listen(lfd, 16) < 0) return 1;
    socklen_t alen = sizeof(addr);
    if (getsockname(lfd, (struct sockaddr *)&addr, &alen) < 0) return 1;
    FILE *pf = fopen(argv[1], "w");
    if (!pf) return 1;
    fprintf(pf, "%d\n", ntohs(addr.sin_port));
    fclose(pf);

    for (;;) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) break;
        send_str(cfd, "220-Welcome to test FTP\r\n220 Ready\r\n");
        char user[64] = {0};
        int authed = 0, dlfd = -1;
        char line[512];
        while (read_line(cfd, line, sizeof(line)) >= 0) {
            if (strncmp(line, "USER ", 5) == 0) {
                snprintf(user, sizeof(user), "%s", line + 5);
                send_str(cfd, "331 Password required\r\n");
            } else if (strncmp(line, "PASS ", 5) == 0) {
                const char *pw = line + 5;
                if (strcmp(user, "anonymous") == 0 ||
                    (strcmp(user, "alice") == 0 && strcmp(pw, "secret") == 0)) {
                    authed = 1;
                    send_str(cfd, "230 Logged in\r\n");
                } else {
                    send_str(cfd, "530 Login incorrect\r\n");
                }
            } else if (strncmp(line, "TYPE ", 5) == 0) {
                send_str(cfd, "200 Type set to I\r\n");
            } else if (strcmp(line, "PASV") == 0) {
                if (dlfd >= 0) close(dlfd);
                dlfd = socket(AF_INET, SOCK_STREAM, 0);
                struct sockaddr_in da = {0};
                da.sin_family = AF_INET;
                da.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                da.sin_port = 0;
                bind(dlfd, (struct sockaddr *)&da, sizeof(da));
                listen(dlfd, 4);
                socklen_t dlen = sizeof(da);
                getsockname(dlfd, (struct sockaddr *)&da, &dlen);
                unsigned p = ntohs(da.sin_port);
                char msg[128];
                snprintf(msg, sizeof(msg), "227 Entering Passive Mode (127,0,0,1,%u,%u)\r\n",
                    p >> 8, p & 0xff);
                send_str(cfd, msg);
            } else if (strncmp(line, "SIZE ", 5) == 0) {
                char path[512];
                snprintf(path, sizeof(path), "%s/%s", root, line + 5);
                struct stat st;
                if (stat(path, &st) == 0) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "213 %ld\r\n", (long)st.st_size);
                    send_str(cfd, msg);
                } else {
                    send_str(cfd, "550 No such file\r\n");
                }
            } else if (strcmp(line, "LIST") == 0 || strncmp(line, "LIST ", 5) == 0) {
                if (!authed || dlfd < 0) { send_str(cfd, "550 Not ready\r\n"); continue; }
                int dfd = accept(dlfd, NULL, NULL);
                send_str(cfd, "150 Opening data connection\r\n");
                send_str(dfd, "big.bin\r\nhello.txt\r\n");
                close(dfd);
                close(dlfd);
                dlfd = -1;
                send_str(cfd, "226 Transfer complete\r\n");
            } else if (strncmp(line, "RETR ", 5) == 0) {
                char path[512];
                snprintf(path, sizeof(path), "%s/%s", root, line + 5);
                FILE *f = authed ? fopen(path, "rb") : NULL;
                if (!f || dlfd < 0) {
                    if (f) fclose(f);
                    send_str(cfd, "550 No such file\r\n");
                    if (dlfd >= 0) { close(dlfd); dlfd = -1; }
                    continue;
                }
                int dfd = accept(dlfd, NULL, NULL);
                send_str(cfd, "150 Opening data connection\r\n");
                char buf[4096];
                size_t n;
                while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
                    size_t off = 0;
                    while (off < n) {
                        ssize_t w = write(dfd, buf + off, n - off);
                        if (w <= 0) break;
                        off += (size_t)w;
                    }
                }
                fclose(f);
                close(dfd);
                close(dlfd);
                dlfd = -1;
                send_str(cfd, "226 Transfer complete\r\n");
            } else if (strncmp(line, "STOR ", 5) == 0) {
                char path[512];
                snprintf(path, sizeof(path), "%s/%s", root, line + 5);
                FILE *f = authed ? fopen(path, "wb") : NULL;
                if (!f || dlfd < 0) {
                    if (f) fclose(f);
                    send_str(cfd, "550 Cannot store file\r\n");
                    if (dlfd >= 0) { close(dlfd); dlfd = -1; }
                    continue;
                }
                int dfd = accept(dlfd, NULL, NULL);
                send_str(cfd, "150 Ready to receive\r\n");
                char buf[4096];
                ssize_t n;
                while ((n = read(dfd, buf, sizeof(buf))) > 0)
                    fwrite(buf, 1, (size_t)n, f);
                fclose(f);
                close(dfd);
                close(dlfd);
                dlfd = -1;
                send_str(cfd, "226 Transfer complete\r\n");
            } else if (strcmp(line, "QUIT") == 0) {
                send_str(cfd, "221 Goodbye\r\n");
                break;
            } else {
                send_str(cfd, "502 Not implemented\r\n");
            }
        }
        if (dlfd >= 0) close(dlfd);
        close(cfd);
    }
    return 0;
}
EOF

cat <<'EOF' > "$d/tftpsrv.c"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void send_err(int fd, struct sockaddr_in *cli, unsigned short code, const char *msg) {
    unsigned char pkt[128];
    pkt[0] = 0; pkt[1] = 5;
    pkt[2] = (unsigned char)(code >> 8);
    pkt[3] = (unsigned char)(code & 0xff);
    size_t n = strlen(msg);
    memcpy(pkt + 4, msg, n + 1);
    sendto(fd, pkt, 4 + n + 1, 0, (struct sockaddr *)cli, sizeof(*cli));
}

static void send_ack(int fd, struct sockaddr_in *cli, unsigned short blk) {
    unsigned char ack[4] = {0, 4, (unsigned char)(blk >> 8), (unsigned char)(blk & 0xff)};
    sendto(fd, ack, 4, 0, (struct sockaddr *)cli, sizeof(*cli));
}

int main(int argc, char **argv) {
    const char *root = argv[2];
    int sfd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) return 1;
    socklen_t alen = sizeof(addr);
    if (getsockname(sfd, (struct sockaddr *)&addr, &alen) < 0) return 1;
    FILE *pf = fopen(argv[1], "w");
    if (!pf) return 1;
    fprintf(pf, "%d\n", ntohs(addr.sin_port));
    fclose(pf);

    for (;;) {
        unsigned char req[1024];
        struct sockaddr_in cli = {0};
        socklen_t clen = sizeof(cli);
        ssize_t r = recvfrom(sfd, req, sizeof(req), 0, (struct sockaddr *)&cli, &clen);
        if (r < 4) continue;
        unsigned short op = (unsigned short)((req[0] << 8) | req[1]);
        char *fname = (char *)(req + 2);
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", root, fname);

        // open a distinct ephemeral TID socket per transfer (RFC 1350)
        int tfd = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in ta = {0};
        ta.sin_family = AF_INET;
        ta.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ta.sin_port = 0;
        bind(tfd, (struct sockaddr *)&ta, sizeof(ta));
        struct timeval tv = {2, 0};
        setsockopt(tfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        if (op == 1) {
            FILE *f = fopen(path, "rb");
            if (!f) {
                send_err(tfd, &cli, 1, "File not found");
                close(tfd);
                continue;
            }
            unsigned short blk = 1;
            for (;;) {
                unsigned char pkt[516];
                pkt[0] = 0; pkt[1] = 3;
                pkt[2] = (unsigned char)(blk >> 8);
                pkt[3] = (unsigned char)(blk & 0xff);
                size_t n = fread(pkt + 4, 1, 512, f);
                sendto(tfd, pkt, 4 + n, 0, (struct sockaddr *)&cli, sizeof(cli));
                unsigned char ack[64];
                ssize_t ar = recvfrom(tfd, ack, sizeof(ack), 0, NULL, NULL);
                if (ar < 4) break;
                if (n < 512) break;
                blk++;
            }
            fclose(f);
        } else if (op == 2) {
            FILE *f = fopen(path, "wb");
            if (!f) {
                send_err(tfd, &cli, 2, "Access violation");
                close(tfd);
                continue;
            }
            send_ack(tfd, &cli, 0);
            unsigned short expected = 1;
            for (;;) {
                unsigned char pkt[520];
                ssize_t dr = recvfrom(tfd, pkt, sizeof(pkt), 0, NULL, NULL);
                if (dr < 4) break;
                unsigned short dop = (unsigned short)((pkt[0] << 8) | pkt[1]);
                unsigned short blk = (unsigned short)((pkt[2] << 8) | pkt[3]);
                if (dop != 3) break;
                if (blk == expected) {
                    if (dr > 4) fwrite(pkt + 4, 1, (size_t)(dr - 4), f);
                    send_ack(tfd, &cli, blk);
                    expected++;
                    if (dr - 4 < 512) break;
                } else {
                    send_ack(tfd, &cli, blk);
                }
            }
            fclose(f);
        }
        close(tfd);
    }
    return 0;
}
EOF

cc -O2 "$d/srv.c" -o "$d/srv" || exit 1
cc -O2 "$d/ftpsrv.c" -o "$d/ftpsrv" || exit 1
cc -O2 "$d/tftpsrv.c" -o "$d/tftpsrv" || exit 1

cat <<'EOF' > "$d/h2srv.c"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int read_exact(int fd, uint8_t *buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);
        if (r <= 0) return 0;
        off += (size_t)r;
    }
    return 1;
}

static int write_all(int fd, const uint8_t *buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t r = write(fd, buf + off, n - off);
        if (r <= 0) return 0;
        off += (size_t)r;
    }
    return 1;
}

static int send_frame(int fd, uint8_t type, uint8_t flags, uint32_t sid,
                      const uint8_t *pay, size_t len) {
    uint8_t hdr[9];
    hdr[0] = (uint8_t)(len >> 16);
    hdr[1] = (uint8_t)(len >> 8);
    hdr[2] = (uint8_t)(len);
    hdr[3] = type;
    hdr[4] = flags;
    hdr[5] = (uint8_t)((sid >> 24) & 0x7f);
    hdr[6] = (uint8_t)(sid >> 16);
    hdr[7] = (uint8_t)(sid >> 8);
    hdr[8] = (uint8_t)(sid);
    if (!write_all(fd, hdr, 9)) return 0;
    if (len > 0 && !write_all(fd, pay, len)) return 0;
    return 1;
}

static int read_frame(int fd, uint8_t *type, uint8_t *flags, uint32_t *sid,
                      uint8_t *pay, size_t cap, size_t *len_out) {
    uint8_t hdr[9];
    if (!read_exact(fd, hdr, 9)) return 0;
    size_t len = ((size_t)hdr[0] << 16) | ((size_t)hdr[1] << 8) | hdr[2];
    if (len > cap) return 0;
    if (len > 0 && !read_exact(fd, pay, len)) return 0;
    *type = hdr[3];
    *flags = hdr[4];
    *sid = (((uint32_t)hdr[5] & 0x7f) << 24) | ((uint32_t)hdr[6] << 16) |
           ((uint32_t)hdr[7] << 8) | hdr[8];
    *len_out = len;
    return 1;
}

static size_t dec_int(const uint8_t *b, size_t n, size_t *p, int pfx) {
    size_t mask = (1u << pfx) - 1;
    size_t v = b[(*p)++] & mask;
    if (v < mask) return v;
    int m = 0;
    while (*p < n) {
        uint8_t c = b[(*p)++];
        v += (size_t)(c & 0x7f) << m;
        m += 7;
        if (!(c & 0x80)) break;
    }
    return v;
}

static void dec_str(const uint8_t *b, size_t n, size_t *p, char *out, size_t cap) {
    size_t slen = dec_int(b, n, p, 7);
    size_t cp = slen < cap - 1 ? slen : cap - 1;
    if (*p + slen <= n) {
        memcpy(out, b + *p, cp);
        out[cp] = 0;
        *p += slen;
    } else {
        out[0] = 0;
        *p = n;
    }
}

static void parse_req_hpack(const uint8_t *b, size_t n,
                            char *method, char *path, char *xtest) {
    size_t p = 0;
    while (p < n) {
        uint8_t c = b[p];
        if (c & 0x80) {
            size_t idx = dec_int(b, n, &p, 7);
            if (idx == 2) strcpy(method, "GET");
            else if (idx == 3) strcpy(method, "POST");
            else if (idx == 4) strcpy(path, "/");
        } else if ((c & 0xe0) == 0x20) {
            dec_int(b, n, &p, 5);
        } else {
            int pfx = (c & 0xc0) == 0x40 ? 6 : 4;
            size_t idx = dec_int(b, n, &p, pfx);
            char name[128] = {0}, val[256] = {0};
            if (idx == 0) dec_str(b, n, &p, name, sizeof(name));
            else if (idx == 2) strcpy(name, ":method");
            else if (idx == 4) strcpy(name, ":path");
            dec_str(b, n, &p, val, sizeof(val));
            if (strcmp(name, ":method") == 0) snprintf(method, 16, "%s", val);
            else if (strcmp(name, ":path") == 0) snprintf(path, 256, "%s", val);
            else if (strcmp(name, "x-test") == 0) snprintf(xtest, 128, "%s", val);
        }
    }
}

static void handle_client(int cfd) {
    uint8_t preface[24];
    if (!read_exact(cfd, preface, 24) ||
        memcmp(preface, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24) != 0)
        return;

    // send empty server SETTINGS
    if (!send_frame(cfd, 4, 0, 0, NULL, 0)) return;

    int conn_win = 65535, stream_win = 65535;
    char method[16] = "GET", path[256] = "/", xtest[128] = "none";
    char body[2048] = {0};
    size_t blen = 0;
    uint32_t req_sid = 0;
    int req_done = 0;

    uint8_t pay[32768];
    while (!req_done) {
        uint8_t type, flags;
        uint32_t sid;
        size_t len;
        if (!read_frame(cfd, &type, &flags, &sid, pay, sizeof(pay), &len)) return;
        if (type == 4) {
            if (!(flags & 1)) {
                for (size_t off = 0; off + 6 <= len; off += 6) {
                    uint16_t id = (uint16_t)((pay[off] << 8) | pay[off + 1]);
                    uint32_t v = ((uint32_t)pay[off + 2] << 24) | ((uint32_t)pay[off + 3] << 16) |
                                 ((uint32_t)pay[off + 4] << 8) | pay[off + 5];
                    if (id == 4) stream_win = (int)v;
                }
                send_frame(cfd, 4, 1, 0, NULL, 0);
            }
        } else if (type == 8 && len == 4) {
            uint32_t inc = (((uint32_t)pay[0] & 0x7f) << 24) | ((uint32_t)pay[1] << 16) |
                           ((uint32_t)pay[2] << 8) | pay[3];
            if (sid == 0) conn_win += (int)inc;
            else if (sid == req_sid) stream_win += (int)inc;
        } else if (type == 1) {
            req_sid = sid;
            parse_req_hpack(pay, len, method, path, xtest);
            if (flags & 1) req_done = 1;
        } else if (type == 0 && sid == req_sid) {
            size_t cp = len < sizeof(body) - 1 - blen ? len : sizeof(body) - 1 - blen;
            if (cp > 0) {
                memcpy(body + blen, pay, cp);
                blen += cp;
                body[blen] = 0;
            }
            if (flags & 1) req_done = 1;
        }
    }

    if (strcmp(path, "/hello") == 0) {
        // HPACK: dyn table size update (4096), :status 200 (indexed 8),
        // incremental-indexed content-type: text/plain (Huffman value),
        // incremental-indexed x-dyn: cached (literal),
        // literal-without-indexing x-huff: h2-works! (both Huffman),
        // indexed dyn entry 62 (x-dyn: cached)
        static const uint8_t hdrs[] = {
            0x3f, 0xe1, 0x1f,                                           // dyn size update 4096
            0x88,                                                       // :status: 200
            0x5f,                                                       // inc idx name 31 (content-type)
            0x87, 0x49, 0x7c, 0xa5, 0x8a, 0xe8, 0x19, 0xaa,             // huff "text/plain"
            0x40,                                                       // inc idx literal name
            0x05, 'x', '-', 'd', 'y', 'n',                              // "x-dyn"
            0x06, 'c', 'a', 'c', 'h', 'e', 'd',                         // "cached"
            0x00,                                                       // without idx literal name
            0x85, 0xf2, 0xb4, 0xf6, 0xcb, 0x2f,                         // huff "x-huff"
            0x88, 0x9c, 0x4b, 0x78, 0x3d, 0x9d, 0x51, 0xfc, 0x7f,       // huff "h2-works!"
            0xbe,                                                       // indexed 62 (x-dyn: cached)
        };
        if (strcmp(method, "HEAD") == 0) {
            send_frame(cfd, 1, 0x05, req_sid, hdrs, sizeof(hdrs));
        } else {
            send_frame(cfd, 1, 0x04, req_sid, hdrs, sizeof(hdrs));
            const char *msg = "hello h2\n";
            send_frame(cfd, 0, 0x01, req_sid, (const uint8_t *)msg, strlen(msg));
        }
    } else if (strcmp(path, "/ping") == 0) {
        // send PING and verify client replies with matching PING ACK
        const uint8_t ping[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
        send_frame(cfd, 6, 0, 0, ping, 8);
        int ok = 0;
        for (int tries = 0; tries < 8; tries++) {
            uint8_t type, flags;
            uint32_t sid;
            size_t len;
            if (!read_frame(cfd, &type, &flags, &sid, pay, sizeof(pay), &len)) break;
            if (type == 6 && (flags & 1) && len == 8 && memcmp(pay, ping, 8) == 0) {
                ok = 1;
                break;
            }
        }
        uint8_t st = ok ? 0x88 : 0x8e;  // 200 or 500
        send_frame(cfd, 1, 0x04, req_sid, &st, 1);
        const char *msg = ok ? "pong\n" : "fail\n";
        send_frame(cfd, 0, 0x01, req_sid, (const uint8_t *)msg, strlen(msg));
    } else if (strcmp(path, "/echo") == 0) {
        uint8_t st = 0x88;
        send_frame(cfd, 1, 0x04, req_sid, &st, 1);
        char resp[512];
        int rlen = snprintf(resp, sizeof(resp), "method=%s x-test=%s body=%s\n", method, xtest, body);
        send_frame(cfd, 0, 0x01, req_sid, (const uint8_t *)resp, (size_t)rlen);
    } else if (strcmp(path, "/big") == 0) {
        // send 300 KiB strictly respecting conn_win and stream_win
        uint8_t st = 0x88;
        send_frame(cfd, 1, 0x04, req_sid, &st, 1);
        size_t total = 300 * 1024;
        size_t sent = 0;
        uint8_t chunk[16384];
        while (sent < total) {
            while (conn_win <= 0 || stream_win <= 0) {
                uint8_t type, flags;
                uint32_t sid;
                size_t len;
                if (!read_frame(cfd, &type, &flags, &sid, pay, sizeof(pay), &len)) return;
                if (type == 8 && len == 4) {
                    uint32_t inc = (((uint32_t)pay[0] & 0x7f) << 24) | ((uint32_t)pay[1] << 16) |
                                   ((uint32_t)pay[2] << 8) | pay[3];
                    if (sid == 0) conn_win += (int)inc;
                    else if (sid == req_sid) stream_win += (int)inc;
                } else if (type == 4 && !(flags & 1)) {
                    send_frame(cfd, 4, 1, 0, NULL, 0);
                }
            }
            size_t left = total - sent;
            size_t n = left > sizeof(chunk) ? sizeof(chunk) : left;
            if ((int)n > conn_win) n = (size_t)conn_win;
            if ((int)n > stream_win) n = (size_t)stream_win;
            for (size_t i = 0; i < n; i++)
                chunk[i] = (uint8_t)(((sent + i) * 37 + 13) & 0xff);
            uint8_t fl = (sent + n == total) ? 0x01 : 0x00;
            if (!send_frame(cfd, 0, fl, req_sid, chunk, n)) return;
            sent += n;
            conn_win -= (int)n;
            stream_win -= (int)n;
        }
    } else if (strcmp(path, "/redir") == 0) {
        // :status: 302 (literal idx 8), location: /hello (literal idx 46)
        static const uint8_t hdrs[] = {
            0x08, 0x03, '3', '0', '2',
            0x0f, 0x1f, 0x06, '/', 'h', 'e', 'l', 'l', 'o',
        };
        send_frame(cfd, 1, 0x05, req_sid, hdrs, sizeof(hdrs));
    } else {
        uint8_t st = 0x8d;  // :status: 404
        send_frame(cfd, 1, 0x04, req_sid, &st, 1);
        const char *msg = "not found";
        send_frame(cfd, 0, 0x01, req_sid, (const uint8_t *)msg, strlen(msg));
    }
}

int main(int argc, char **argv) {
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) return 1;
    if (listen(lfd, 16) < 0) return 1;
    socklen_t alen = sizeof(addr);
    if (getsockname(lfd, (struct sockaddr *)&addr, &alen) < 0) return 1;
    FILE *pf = fopen(argv[1], "w");
    if (!pf) return 1;
    fprintf(pf, "%d\n", ntohs(addr.sin_port));
    fclose(pf);

    for (;;) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) break;
        handle_client(cfd);
        shutdown(cfd, SHUT_WR);
        char drain[256];
        while (read(cfd, drain, sizeof(drain)) > 0) {}
        close(cfd);
    }
    return 0;
}
EOF
cc -O2 "$d/h2srv.c" -o "$d/h2srv" || exit 1

# prepare test fixtures for FTP and TFTP
printf 'hello world\n' > "$d/ftp/hello.txt"
printf 'hello world\n' > "$d/tftp/hello.txt"
awk 'BEGIN { for (i = 0; i < 24576; i++) printf "%c", (i * 31 + 7) % 256 }' > "$d/ftp/big.bin"
awk 'BEGIN { for (i = 0; i < 512; i++) printf "%c", (i * 13 + 3) % 256 }' > "$d/tftp/exact512.bin"
awk 'BEGIN { for (i = 0; i < 1300; i++) printf "%c", (i * 29 + 11) % 256 }' > "$d/tftp/multi.bin"
awk 'BEGIN { for (i = 0; i < 307200; i++) printf "%c", (i * 37 + 13) % 256 }' > "$d/h2_big.bin"

printf 'hello gzip compressed!\n' | gzip -c > "$d/gz.bin"
"$d/srv" "$d/port" "$d/gz.bin" &
PID=$!
"$d/ftpsrv" "$d/fport" "$d/ftp" &
FPID=$!
"$d/tftpsrv" "$d/tport" "$d/tftp" &
TPID=$!
"$d/h2srv" "$d/h2port" &
H2PID=$!
trap 'kill $PID $FPID $TPID $H2PID 2>/dev/null; wait $PID $FPID $TPID $H2PID 2>/dev/null; rm -rf "$d"' EXIT

i=0
while [ ! -s "$d/port" ] || [ ! -s "$d/fport" ] || [ ! -s "$d/tport" ] || [ ! -s "$d/h2port" ]; do
    [ $i -ge 50 ] && exit 1
    sleep 0.05
    i=$((i + 1))
done
PORT=$(cat "$d/port")
FPORT=$(cat "$d/fport")
TPORT=$(cat "$d/tport")
H2PORT=$(cat "$d/h2port")
[ -n "$PORT" ] && [ -n "$FPORT" ] && [ -n "$TPORT" ] && [ -n "$H2PORT" ] || exit 1
BASE="http://127.0.0.1:$PORT"
FBASE="ftp://127.0.0.1:$FPORT"
TBASE="tftp://127.0.0.1:$TPORT"
H2BASE="http://127.0.0.1:$H2PORT"

run() {
    label=$1
    shift
    printf '== %s\n' "$label"
    $PROG "$@" > "$d/out" 2> "$d/err"
    echo "-- exit $?"
    tr -d '\r' < "$d/out"
    sed "s|$d/||g; s/^/E: /" "$d/err"
}

run "GET /hello" "$BASE/hello"
run "GET /chunked" "$BASE/chunked"
run "GET /eof" "$BASE/eof"
run "POST /echo" -d "a=1&b=2" -H "X-Test: ok" "$BASE/echo"
run "HEAD /hello" -I "$BASE/hello"
run "GET -i /hello" -i "$BASE/hello"
run "GET -o /hello" -o "$d/saved" "$BASE/hello"
printf '== saved\n'
cat "$d/saved"
run "GET -f /404" -f "$BASE/404"
run "GET -fs /404" -f -s "$BASE/404"
run "GET -L /redir" -L "$BASE/redir"

printf '== GET -O /hello\n'
(cd "$d" && $PROG -O "$BASE/hello") > "$d/out" 2> "$d/err"
echo "-- exit $?"
cat "$d/hello"
run "GET --compressed /gzip" --compressed "$BASE/gzip"
run "GET -C 10 /range" -C 10 "$BASE/range"
printf '0123456789' > "$d/resumed"
run "GET -C - -o /range" -C - -o "$d/resumed" "$BASE/range"
printf '== resumed\n'
cat "$d/resumed"

# HTTP/2 (h2c) tests
run "H2 GET -i /hello" --http2-prior-knowledge -i "$H2BASE/hello"
run "H2 HEAD /hello" --http2-prior-knowledge -I "$H2BASE/hello"
run "H2 POST /echo" --http2-prior-knowledge -d "a=1&b=2" -H "X-Test: h2ok" "$H2BASE/echo"
run "H2 PING /ping" --http2-prior-knowledge "$H2BASE/ping"
run "H2 GET big flow-control" --http2-prior-knowledge -o "$d/h2_big.out" "$H2BASE/big"
cmp -s "$d/h2_big.bin" "$d/h2_big.out" && echo "cmp ok" || echo "cmp FAIL"
run "H2 GET -f /404" --http2-prior-knowledge -f "$H2BASE/404"
run "H2 GET -L /redir" --http2-prior-knowledge -L "$H2BASE/redir"

# FTP tests
run "FTP RETR /hello.txt" "$FBASE/hello.txt"
run "FTP RETR binary" -o "$d/ftp_big.out" "$FBASE/big.bin"
cmp -s "$d/ftp/big.bin" "$d/ftp_big.out" && echo "cmp ok" || echo "cmp FAIL"
run "FTP LIST /" "$FBASE/"
run "FTP -T upload" -T "$d/ftp/big.bin" "$FBASE/uploaded.bin"
cmp -s "$d/ftp/big.bin" "$d/ftp/uploaded.bin" && echo "cmp ok" || echo "cmp FAIL"
run "FTP -u auth" -u "alice:secret" "$FBASE/hello.txt"
run "FTP url auth" "ftp://alice:secret@127.0.0.1:$FPORT/hello.txt"
run "FTP bad auth" -u "alice:wrong" "$FBASE/hello.txt"
run "FTP -I -v SIZE" -I -v "$FBASE/hello.txt"
run "FTP 550" "$FBASE/missing.txt"

# TFTP tests
run "TFTP RRQ small" "$TBASE/hello.txt"
run "TFTP RRQ exact 512" -o "$d/tftp_512.out" "$TBASE/exact512.bin"
cmp -s "$d/tftp/exact512.bin" "$d/tftp_512.out" && echo "cmp ok" || echo "cmp FAIL"
run "TFTP RRQ multi-block" -o "$d/tftp_multi.out" "$TBASE/multi.bin"
cmp -s "$d/tftp/multi.bin" "$d/tftp_multi.out" && echo "cmp ok" || echo "cmp FAIL"
run "TFTP WRQ exact 512" -T "$d/tftp/exact512.bin" "$TBASE/up512.bin"
cmp -s "$d/tftp/exact512.bin" "$d/tftp/up512.bin" && echo "cmp ok" || echo "cmp FAIL"
run "TFTP WRQ multi-block" -T "$d/tftp/multi.bin" "$TBASE/upmulti.bin"
cmp -s "$d/tftp/multi.bin" "$d/tftp/upmulti.bin" && echo "cmp ok" || echo "cmp FAIL"
run "TFTP ERROR" "$TBASE/nope.txt"

run "help" --help
run "unsupported protocol" "gopher://example.com/"
run "missing url"
