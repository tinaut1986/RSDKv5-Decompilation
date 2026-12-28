#ifndef NET_TURN_HPP
#define NET_TURN_HPP

// A TURN client (RFC 5766, over UDP), as small as netplay needs: the public relay that video calls fall back on when no
// router lets two people reach each other. One console with an account is enough: it gets a public address on the relay, and
// the other one just sends there. The game's own socket is used, and nobody waits: Tick and Packet do it all.
// Included by NetUdp.cpp (its Addr, SendTo, Random).

namespace Digest
{
inline uint32_t Rol(uint32_t x, int n) { return x << n | x >> (32 - n); }

// MD5 and SHA-1, that TURN's passwords are made of, over messages in one piece
inline void Pad(std::string &m, bool big)
{
    const uint64_t bits = (uint64_t)m.size() * 8;
    m += (char)0x80;
    while (m.size() % 64 != 56) m += (char)0;
    for (int i = 0; i < 8; ++i) m += (char)(bits >> (big ? 56 - 8 * i : 8 * i));
}
inline std::string Md5(std::string m)
{
    static const uint8_t turn[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    uint32_t k[64];
    for (int i = 0; i < 64; ++i) k[i] = (uint32_t)(int64_t)floor(fabs(sin((double)(i + 1))) * 4294967296.0);
    Pad(m, false);
    for (size_t at = 0; at < m.size(); at += 64) {
        uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint8_t)m[at + 4 * i] | (uint32_t)(uint8_t)m[at + 4 * i + 1] << 8 | (uint32_t)(uint8_t)m[at + 4 * i + 2] << 16 | (uint32_t)(uint8_t)m[at + 4 * i + 3] << 24;
        for (int i = 0; i < 64; ++i) {
            const uint32_t f = i < 16 ? (b & c) | (~b & d) : i < 32 ? (d & b) | (~d & c) : i < 48 ? b ^ c ^ d : c ^ (b | ~d);
            const int g      = i < 16 ? i : i < 32 ? (5 * i + 1) % 16 : i < 48 ? (3 * i + 5) % 16 : 7 * i % 16;
            const uint32_t t = d;
            d                = c;
            c                = b;
            b += Rol(a + f + k[i] + w[g], turn[i / 16 * 4 + i % 4]);
            a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d;
    }
    std::string out;
    for (int i = 0; i < 16; ++i) out += (char)(h[i / 4] >> (8 * (i % 4)));
    return out;
}
inline std::string Sha1(std::string m)
{
    uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    Pad(m, true);
    for (size_t at = 0; at < m.size(); at += 64) {
        uint32_t w[80], v[5];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)(uint8_t)m[at + 4 * i] << 24 | (uint32_t)(uint8_t)m[at + 4 * i + 1] << 16 | (uint32_t)(uint8_t)m[at + 4 * i + 2] << 8 | (uint8_t)m[at + 4 * i + 3];
        for (int i = 16; i < 80; ++i) w[i] = Rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        memcpy(v, h, sizeof(v));
        for (int i = 0; i < 80; ++i) {
            const uint32_t f = i < 20 ? (v[1] & v[2]) | (~v[1] & v[3]) : i >= 40 && i < 60 ? (v[1] & v[2]) | (v[1] & v[3]) | (v[2] & v[3]) : v[1] ^ v[2] ^ v[3];
            static const uint32_t k[4] = { 0x5a827999, 0x6ed9eba1, 0x8f1bbcdc, 0xca62c1d6 };
            const uint32_t t           = Rol(v[0], 5) + f + v[4] + k[i / 20] + w[i];
            v[4] = v[3], v[3] = v[2], v[2] = Rol(v[1], 30), v[1] = v[0], v[0] = t;
        }
        for (int i = 0; i < 5; ++i) h[i] += v[i];
    }
    std::string out;
    for (int i = 0; i < 20; ++i) out += (char)(h[i / 4] >> (24 - 8 * (i % 4)));
    return out;
}
inline std::string HmacSha1(const std::string &key, const std::string &m) // a key of at most 64 bytes
{
    std::string in(64, 0x36), out(64, 0x5c);
    for (size_t i = 0; i < key.size() && i < 64; ++i) in[i] = (char)(in[i] ^ key[i]), out[i] = (char)(out[i] ^ key[i]);
    return Sha1(out + Sha1(in + m));
}
} // namespace Digest

struct Turn {
    enum State { ASKING, READY, FAILED } state = ASKING;
    Addr server, relayed; // `relayed`: our public address on the relay
    int why = 0;          // FAILED: the server's error, 0: silence

    Turn(int socket, const Addr &s, const char *u, const char *p) : server(s), relayed(MakeAddr(0, 0)), fd(socket), user(u), pass(p) {}

    // The relay only lets in who is announced (an address, any port): the other console's
    void Permit(uint32_t ip)
    {
        if (!ip)
            return;
        for (int i = 0; i < count; ++i)
            if (peers[i] == ip)
                return;
        peers[count < MAX ? count++ : MAX - 1] = ip;
        permitted                              = false;
        permitAt                               = NowMs() - 500;
    }

    void Tick(uint32_t now)
    {
        if (state == ASKING && now - last >= 500) {
            last = now;
            if (++tries > 12) {
                state = FAILED;
                return;
            }
            Request(ALLOCATE, Attr(0x0019, std::string("\x11\0\0\0", 4)), !realm.empty()); // UDP
        }
        if (state != READY)
            return;
        if (now - refreshAt >= (refreshed ? 240000u : 1000u)) { // an allocation lives ten minutes
            refreshAt = now, refreshed = false;
            Request(REFRESH, Attr(0x000D, std::string("\0\0\x02\x58", 4)), true);
        }
        if (count && now - permitAt >= (permitted ? 200000u : 500u)) { // a permission five
            permitAt = now, permitted = false;
            std::string all;
            for (int i = 0; i < count; ++i) all += Attr(0x0012, Xor(MakeAddr(peers[i], 0)));
            Request(PERMIT, all, true);
        }
    }

    // From the relay? Then true, and `*size` >= 0 when it carried something: `data` holds it, `from` who sent it.
    bool Packet(Addr *from, uint8_t *data, int *size)
    {
        if (!Same(*from, server))
            return false;
        const std::string m((const char *)data, (size_t)*size);
        *size = -1;
        if (m.size() < 20 || memcmp(m.data() + 4, "\x21\x12\xA4\x42", 4))
            return true;
        const int type = (uint8_t)m[0] << 8 | (uint8_t)m[1];
        if (type == 0x0017) { // Data: from a peer
            const std::string peer = Find(m, 0x0012), what = Find(m, 0x0013);
            if (peer.size() == 8 && !what.empty()) {
                *from = UnXor(peer);
                memcpy(data, what.data(), what.size());
                *size = (int)what.size();
            }
            return true;
        }
        const int method = type & ~0x0110;
        if (m.compare(8, 12, id[method & 15], 12)) // the answer to an older question of ours, or to nobody's
            return true;
        if ((type & 0x0110) == 0x0110) {
            const std::string e = Find(m, 0x0009);
            const int code      = e.size() >= 4 ? (e[2] & 7) * 100 + (uint8_t)e[3] : 0;
            const std::string n = Find(m, 0x0015), r = Find(m, 0x0014);
            if (code == 438 || (code == 401 && realm.empty())) { // the usual first answer; or our nonce has aged
                if (!r.empty()) {
                    realm = r;
                    key   = Digest::Md5(user + ":" + realm + ":" + pass);
                }
                nonce = n;
                last = refreshAt = permitAt = NowMs() - 1000; // again at once
            }
            else if (state == ASKING)
                state = FAILED, why = code;
            return true;
        }
        if ((type & 0x0110) != 0x0100)
            return true;
        if (method == ALLOCATE && state == ASKING) {
            const std::string a = Find(m, 0x0016);
            if (a.size() == 8) {
                relayed   = UnXor(a);
                state     = READY;
                refreshAt = NowMs(), refreshed = true;
            }
        }
        else if (method == REFRESH)
            refreshed = true;
        else if (method == PERMIT)
            permitted = true;
        return true;
    }

    void Send(const Addr &to, const void *data, size_t n)
    {
        if (state != READY)
            return;
        char i[12];
        Random(i, sizeof(i));
        Post(0x0016, std::string(i, 12), Attr(0x0012, Xor(to)) + Attr(0x0013, std::string((const char *)data, n)));
    }

    void Release() // the relay may give our place to someone else
    {
        if (state == READY)
            Request(REFRESH, Attr(0x000D, std::string(4, 0)), true);
        state = FAILED;
    }

private:
    enum { ALLOCATE = 3, REFRESH = 4, PERMIT = 8, MAX = 4 };
    int fd;
    std::string user, pass, realm, nonce, key;
    char id[16][12] = {};
    uint32_t last = NowMs() - 500, refreshAt = 0, permitAt = 0, peers[MAX];
    int tries = 0, count = 0;
    bool refreshed = false, permitted = false;

    static std::string Short(size_t v) { return std::string(1, (char)(v >> 8)) + (char)v; }
    static std::string Attr(int type, const std::string &v) { return Short((size_t)type) + Short(v.size()) + v + std::string((4 - v.size() % 4) % 4, 0); }
    static std::string Xor(const Addr &a)
    {
        const uint16_t p  = a.sin_port ^ htons(0x2112);
        const uint32_t ip = a.sin_addr.s_addr ^ htonl(0x2112A442);
        return std::string("\0\x01", 2) + std::string((const char *)&p, 2) + std::string((const char *)&ip, 4);
    }
    static Addr UnXor(const std::string &v)
    {
        uint16_t p;
        uint32_t ip;
        memcpy(&p, &v[2], 2), memcpy(&ip, &v[4], 4);
        return MakeAddr(ip ^ htonl(0x2112A442), p ^ htons(0x2112));
    }
    static std::string Find(const std::string &m, int type)
    {
        for (size_t at = 20; at + 4 <= m.size();) {
            const int t      = (uint8_t)m[at] << 8 | (uint8_t)m[at + 1];
            const size_t len = (size_t)((uint8_t)m[at + 2] << 8 | (uint8_t)m[at + 3]);
            if (at + 4 + len > m.size())
                break;
            if (t == type)
                return m.substr(at + 4, len);
            at += 4 + ((len + 3) & ~(size_t)3);
        }
        return std::string();
    }
    static std::string Head(int type, size_t len, const std::string &i) { return Short((size_t)type) + Short(len) + std::string("\x21\x12\xA4\x42", 4) + i; }
    void Post(int type, const std::string &i, const std::string &body)
    {
        const std::string m = Head(type, body.size(), i) + body;
        SendTo(fd, server, m.data(), m.size());
    }
    void Request(int method, std::string body, bool signedOne)
    {
        Random(id[method], 12);
        const std::string i(id[method], 12);
        if (signedOne) {
            body += Attr(0x0006, user) + Attr(0x0014, realm) + Attr(0x0015, nonce);
            // The signature covers the head as it will be, itself counted in the length
            body += Attr(0x0008, Digest::HmacSha1(key, Head(method, body.size() + 24, i) + body));
        }
        Post(method, i, body);
    }
};

#endif
