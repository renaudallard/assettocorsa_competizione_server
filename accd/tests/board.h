/*
 * Read back a leaderboard section, field by field, the way the client
 * does. A record of the wrong size shows up in the fields after it.
 */

struct board_car {
	uint16_t	car_id;
	uint16_t	status;
	int16_t		ballast;
	float		restrictor;
	uint8_t		missing_pits;
	uint8_t		ntimes;
	float		driver_time[ACC_MAX_DRIVERS_PER_CAR];
	uint16_t	laps;
	uint32_t	time;
	uint8_t		split;
	uint8_t		penalty;
	uint8_t		value;
};

struct board {
	int		 n;
	struct board_car cars[ACC_MAX_CARS];
};

static void
board_die(const char *what)
{
	fprintf(stderr, "FAIL: leaderboard: %s\n", what);
	exit(1);
}

static uint32_t
board_int(struct Reader *r, int bytes)
{
	uint32_t v = 0;
	uint8_t b;
	int i;

	for (i = 0; i < bytes; i++) {
		if (rd_u8(r, &b) < 0)
			board_die("short section");
		v |= (uint32_t)b << (8 * i);
	}
	return v;
}

static void
board_skip(struct Reader *r, int bytes)
{
	while (bytes-- > 0)
		(void)board_int(r, 1);
}

static float
board_float(struct Reader *r)
{
	uint32_t v = board_int(r, 4);
	float f;

	memcpy(&f, &v, sizeof(f));
	return f;
}

/* One car. missing tells whether the record has the missing pit stops. */
static void
board_car(struct Reader *r, int missing, struct board_car *c)
{
	int d, i, n, wide;

	memset(c, 0, sizeof(*c));
	c->car_id = (uint16_t)board_int(r, 2);
	board_skip(r, 4);		/* race number, model, cup */
	c->status = (uint16_t)board_int(r, 2);
	if (board_int(r, 1)) {
		c->ballast = (int16_t)board_int(r, 2);
		c->restrictor = board_float(r);
	}
	if (missing)
		c->missing_pits = (uint8_t)board_int(r, 1);
	c->ntimes = (uint8_t)board_int(r, 1);
	if (c->ntimes > ACC_MAX_DRIVERS_PER_CAR)
		board_die("too many driver times");
	for (d = 0; d < c->ntimes; d++)
		c->driver_time[d] = board_float(r);
	n = (int)board_int(r, 1);
	for (d = 0; d < n; d++) {
		for (i = 0; i < 4; i++)	/* Steam ID and the three names */
			board_skip(r, 4 * (int)board_int(r, 1));
		board_skip(r, 3);	/* category, nationality */
	}
	board_skip(r, 10);		/* driver index, best and last lap */
	c->laps = (uint16_t)board_int(r, 2);
	c->time = board_int(r, 4);
	c->split = (uint8_t)board_int(r, 1);
	wide = board_int(r, 1) != 0;
	for (i = 0; i < 2; i++)		/* last and best splits */
		board_skip(r, (wide ? 4 : 2) * (int)board_int(r, 1));
	c->penalty = (uint8_t)board_int(r, 1);
	c->value = (uint8_t)board_int(r, 1);
}

static void
board_read(const struct ByteBuf *b, struct board *board)
{
	struct Reader r;
	int i, missing;

	rd_init(&r, b->data, b->wpos);
	board_skip(&r, 4);		/* session best lap */
	board_skip(&r, 4 * (int)board_int(&r, 1));	/* and splits */
	missing = board_int(&r, 1) != 0;
	board->n = (int)board_int(&r, 2);
	if (board->n > ACC_MAX_CARS)
		board_die("too many cars");
	for (i = 0; i < board->n; i++)
		board_car(&r, missing, &board->cars[i]);
	board_skip(&r, 2);
	if (rd_remaining(&r) != 0)
		board_die("trailing bytes");
}

/* The leaderboard of the running session, or its final results. */
static void
board_get(struct Server *s, int results, struct board *board)
{
	uint8_t type = s->sessions[s->session.session_index].session_type;
	struct ByteBuf b;

	bb_init(&b);
	if ((results ? write_session_leaderboard_section(&b, s, type,
	    s->session.session_index, 1) :
	    write_leaderboard_section(&b, s)) < 0)
		board_die("not written");
	board_read(&b, board);
	bb_free(&b);
}
