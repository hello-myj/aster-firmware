"""Exercise the IDF datagram adapter with lwIP's restricted recvmsg flags."""
import unittest
from test_waveshare import ROOT, run_c


class UdpReceive(unittest.TestCase):
    def test_idf_flags_and_truncated_datagrams(self):
        code = (ROOT / "systems/espidf/components/aster_transport/port.c").read_text()
        adapter = code[code.index("ssize_t aster_idf_recvfrom("):code.index("int aster_idf_secure_random(")]
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <string.h>

/* lwIP accepts DONTWAIT and PEEK as input, and reports TRUNC in msg_flags. */
static int calls;
static ssize_t checked_recvmsg(int fd, struct msghdr *msg, int flags)
{
    calls++;
    if (flags & ~(MSG_DONTWAIT | MSG_PEEK)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    assert(flags & MSG_DONTWAIT);
    return recvmsg(fd, msg, flags);
}
#define recvmsg checked_recvmsg
''' + adapter + r'''
int main(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    assert(s >= 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(bind(s, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    socklen_t len = sizeof(addr);
    assert(getsockname(s, (struct sockaddr *)&addr, &len) == 0);
    struct sockaddr_in peer;
    char buf[4];
    int flags = MSG_DONTWAIT | MSG_TRUNC;
    assert(aster_idf_recvfrom(s, buf, sizeof(buf), flags, (struct sockaddr *)&peer, &len) == -1);
    assert(errno == EAGAIN || errno == EWOULDBLOCK);
    assert(sendto(s, "abcd", 4, 0, (struct sockaddr *)&addr, sizeof(addr)) == 4);
    assert(aster_idf_recvfrom(s, buf, sizeof(buf), flags | MSG_PEEK, (struct sockaddr *)&peer, &len) == 4);
    assert(len == sizeof(peer) && peer.sin_port == addr.sin_port);
    assert(aster_idf_recvfrom(s, buf, sizeof(buf), flags, (struct sockaddr *)&peer, &len) == 4);
    assert(!memcmp(buf, "abcd", 4));
    assert(sendto(s, "oversize", 8, 0, (struct sockaddr *)&addr, sizeof(addr)) == 8);
    assert(aster_idf_recvfrom(s, buf, sizeof(buf), flags, (struct sockaddr *)&peer, &len) > 4);
    assert(sendto(s, "oversize", 8, 0, (struct sockaddr *)&addr, sizeof(addr)) == 8);
    assert(aster_idf_recvfrom(s, buf, sizeof(buf), MSG_DONTWAIT, NULL, NULL) == 4);
    assert(sendto(s, "", 0, 0, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(aster_idf_recvfrom(s, buf, sizeof(buf), flags, (struct sockaddr *)&peer, &len) == 0);
    assert(calls == 6);
    return 0;
}
''')
