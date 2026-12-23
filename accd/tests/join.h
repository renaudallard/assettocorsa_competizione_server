/*
 * Connect a driver to a server that runs inside a unit test. The test
 * plays the client at the other end of a socket pair.
 */

/* Join in the short format, with the fields smoke_handshake.py sends. */
static struct Conn *
join(struct Server *s, const char *steam, int *peer_fd)
{
	struct sockaddr_in peer;
	struct ByteBuf b;
	struct Conn *c;
	int accepted, sv[2];

	memset(&peer, 0, sizeof(peer));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1 ||
	    fcntl(sv[1], F_SETFL, O_NONBLOCK) == -1) {
		perror("socketpair");
		exit(1);
	}
	if ((c = conn_new(s, sv[0], &peer)) == NULL) {
		fprintf(stderr, "conn_new failed\n");
		exit(1);
	}
	bb_init(&b);
	(void)wr_u8(&b, ACP_REQUEST_CONNECTION);
	(void)wr_u16(&b, ACC_PROTOCOL_VERSION);
	(void)wr_str_a(&b, "");			/* password */
	(void)wr_str_a(&b, "Smoke");
	(void)wr_str_a(&b, "Test");
	(void)wr_str_a(&b, "SMK");
	(void)wr_u8(&b, 0);			/* driver category */
	(void)wr_u16(&b, 0);			/* nationality */
	(void)wr_str_a(&b, steam);
	(void)wr_i32(&b, 99);			/* race number */
	(void)wr_u8(&b, 35);			/* car model */
	(void)wr_u8(&b, 0);			/* cup */
	(void)wr_str_a(&b, "Smoke Team");
	accepted = handshake_handle(s, c, b.data, b.wpos) == 0;
	bb_free(&b);
	if (!accepted) {
		fprintf(stderr, "FAIL: %s was not accepted\n", steam);
		exit(1);
	}
	*peer_fd = sv[1];
	return c;
}
