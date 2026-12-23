/*
 * A server with a running session inside a unit test, and drivers that
 * report their splits and laps to it. The test plays each client at the
 * other end of a socket pair.
 */

#define CUT	0x0001
#define OUTLAP	0x0004
#define INLAP	0x0008

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static struct Conn *
add_car(struct Server *s, int idx, int *peer_fd)
{
	struct sockaddr_in peer;
	struct CarEntry *car = &s->cars[idx];
	struct Conn *c;
	int sv[2];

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
	c->state = CONN_AUTH;
	c->car_id = idx;
	c->clock_base_ms = (int64_t)session_green_ms(s);
	car->used = 1;
	car->driver_count = 1;
	car->car_id = (uint16_t)(ACC_CAR_ID_BASE + idx);
	car->race.grid_position = (int16_t)idx;
	*peer_fd = sv[1];
	return c;
}

static struct Server *
setup(uint8_t type, int ncars, struct Conn **c, int *fd)
{
	struct Server *s;
	uint64_t now;
	int i;

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		exit(1);
	}
	server_init(s);
	s->max_connections = ncars;
	s->session_count = 2;
	s->sessions[0].session_type = type;
	s->sessions[0].duration_min = 20;
	s->sessions[0].time_multiplier = 1;
	s->sessions[1] = s->sessions[0];
	session_reset(s, 0);
	now = mono_ms();
	s->session.phase = PHASE_SESSION;
	s->session.ts_valid = 1;
	s->session.green_fired = 1;
	for (i = 0; i < 4; i++)
		s->session.ts[i] = now - 600000;
	for (i = 4; i < 7; i++)
		s->session.ts[i] = now + 600000;
	for (i = 0; i < ncars; i++)
		c[i] = add_car(s, i, &fd[i]);
	return s;
}

static void
teardown(struct Server *s, int ncars, int *fd)
{
	int i;

	server_free(s);
	free(s);
	for (i = 0; i < ncars; i++)
		close(fd[i]);
}

static void
split(struct Server *s, struct Conn *c, uint8_t sector, int32_t clock)
{
	struct ByteBuf b;

	bb_init(&b);
	(void)wr_u8(&b, 0x20);
	(void)wr_i32(&b, 30000);
	(void)wr_u8(&b, sector);
	(void)wr_i32(&b, clock);
	(void)wr_u16(&b, 0);
	(void)h_sector_split_bulk(s, c, b.data, b.wpos);
	bb_free(&b);
}

/* Finish a lap, return whether the driver at fd was told. */
static int
cross(struct Server *s, struct Conn *c, int32_t ms, int32_t clock,
    uint16_t flags, int fd)
{
	struct ByteBuf b;
	unsigned char buf[512];

	while (read(fd, buf, sizeof(buf)) > 0)
		;
	bb_init(&b);
	(void)wr_u8(&b, 0x21);
	(void)wr_i32(&b, ms);
	(void)wr_i32(&b, clock);
	(void)wr_u8(&b, 0);
	(void)wr_u16(&b, flags);
	(void)wr_u8(&b, 0);
	(void)h_sector_split_single(s, c, b.data, b.wpos);
	bb_free(&b);
	return read(fd, buf, sizeof(buf)) > 2 && buf[2] == 0x3b;
}

/* The game of a driver reports a penalty for its own car. */
static void
report(struct Server *s, struct Conn *c, uint8_t category, uint8_t kind,
    int32_t value)
{
	struct ByteBuf b;

	bb_init(&b);
	(void)wr_u8(&b, 0x41);
	(void)wr_u8(&b, category);
	(void)wr_u8(&b, kind);
	(void)wr_u64(&b, 0);
	(void)wr_i32(&b, value);
	(void)h_report_penalty(s, c, b.data, b.wpos);
	bb_free(&b);
}
