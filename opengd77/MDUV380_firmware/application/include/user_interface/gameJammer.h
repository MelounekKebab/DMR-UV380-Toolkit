/*
 * JAMMER - a small first person game for the Games menu, included by menuGames.c only (it uses the framework there).
 *
 * The transmitter station is full of jamming drones. Destroy all of them, then walk into the exit: its wall turns from
 * red to green. Four levels, after the last one they start again with tougher drones.
 *
 *  2 / 8 walk, 4 / 6 or the knob turn, 1 / 3 sidestep (held), 5, Green or SK1 fire, * pause, Red leave.
 *
 * Grid ray casting, 80 columns of 2 pixels, drawn straight into the display buffer. Code and tables are in .hiconst
 * (the flash after the codec), the state is in CCM RAM (.ccmbss, not cleared at start: jmNewGame() sets all of it).
 */
#ifndef _OPENGD77_GAMEJAMMER_H_
#define _OPENGD77_GAMEJAMMER_H_

#define JM_COLD         __attribute__((section(".hiconst.jammer"), noinline))
#define JM_CONST        __attribute__((section(".hiconst.rodata_jammer")))
#define JM_CCM          __attribute__((section(".ccmbss")))

#define JM_MAP          16
#define JM_LEVELS       4
#define JM_THINGS       20
#define JM_COLS         (DISPLAY_SIZE_X / 2)
#define JM_VIEW_Y       GAME_HEADER_H
#define JM_VIEW_H       (DISPLAY_SIZE_Y - JM_VIEW_Y)
#define JM_TICK_MS      50U
#define JM_SHADES       5
#define JM_PLANE        0.66f   // half width of the view at distance 1
#define JM_SCALE        121.0f  // height in pixels of a wall at distance 1
#define JM_NEAR         0.15f
#define JM_RADIUS       0.22f
#define JM_FIRE_TICKS   6
#define JM_MAX_AMMO     99
#define JM_MAX_HEALTH   100

enum { JM_NONE = 0, JM_DRONE, JM_BATTERY, JM_MEDKIT };
enum { JM_WALL_A = 0, JM_WALL_B, JM_EXIT_SHUT, JM_EXIT_OPEN, JM_WALLS };

typedef struct
{
	float   x;
	float   y;
	uint8_t type;
	uint8_t hp;
	uint8_t wait;// ticks until it may shoot again
	uint8_t hurt;// ticks it is still drawn white
} jmThing_t;

typedef struct
{
	float     x;
	float     y;
	float     dx;// where the player looks
	float     dy;
	jmThing_t thing[JM_THINGS];
	float     depth[JM_COLS];
	uint16_t  wall[JM_WALLS][2][JM_SHADES];
	uint16_t  floor;
	uint16_t  ceiling;
	uint16_t  colour[4];// drone, drone eye, battery, medkit
	uint32_t  score;
	uint32_t  lastTick;
	uint8_t   state;
	uint8_t   angle;// 256 to a turn
	uint8_t   level;
	uint8_t   round;
	uint8_t   drones;
	uint8_t   health;
	uint8_t   ammo;
	uint8_t   fireWait;
	uint8_t   hit;// ticks of the red frame
	uint8_t   turning;// ticks a turn key has been held
	char      held;
	bool      fireHeld;
	bool      newRecord;
} jammer_t;

static JM_CCM jammer_t jm;

static const JM_CONST char jmMap[JM_LEVELS][JM_MAP][JM_MAP + 1] =
{
	{
		"################",
		"#P...#.....#..b#",
		"#....#..d..#...#",
		"#....#.....#...#",
		"#..........#.d.#",
		"#....#.....#...#",
		"##.###==.===...#",
		"#....=.....=...#",
		"#.b..=..d......#",
		"#....=.....=...#",
		"#..........=####",
		"#....=.....=...#",
		"####.#==.===.m.#",
		"#......d.......#",
		"#..m.......#...#",
		"############E###"
	},
	{
		"================",
		"=P..=....=....b=",
		"=...=.d..=.....=",
		"=.......#=..d..=",
		"=...=...#......=",
		"=#.##...#=#.####",
		"=.......#......=",
		"=.d.#..........=",
		"=...#..##..##..=",
		"=.b.#..#....#..=",
		"=...#..#.dm.#..=",
		"=...#..#....#..=",
		"=......##..##d.E",
		"=##.#..........=",
		"=.m.#....d....b=",
		"================"
	},
	{
		"################",
		"#b.d....#.....m#",
		"#.====..#.====.#",
		"#.=..=....=..=.#",
		"#.=.d=..#.=b.=.#",
		"#.==.=..#.=.==.#",
		"#.....d.#...d..#",
		"#..##.####.##..#",
		"#..#........#..#",
		"#....#.P..#....#",
		"#..#........#..#",
		"###.##.##.##.###",
		"#......#.......#",
		"#.d.==...==.d..#",
		"#b..==.#.==...m#",
		"######E#########"
	},
	{
		"================",
		"=P.#...b...#..d=",
		"=..#.#####.#.#.=",
		"=..#.#.d.#.#.#.=",
		"=....#...#...#.=",
		"=.####...#####.=",
		"=....#.........=",
		"=##.b###.#.###.=",
		"=d..#....#...#.=",
		"=.#.#.d..#.d.#.=",
		"=.#......#...#m=",
		"=.#####.#####..=",
		"=......d.....#.=",
		"=.#.#####.##.#.=",
		"=m#...b.d..#..dE",
		"================"
	}
};

// sin of 0..64 (a quarter turn) x 16384
static const JM_CONST int16_t jmSine[65] =
{
	0, 402, 804, 1205, 1606, 2006, 2404, 2801, 3196, 3590, 3981, 4370, 4756,
	5139, 5520, 5897, 6270, 6639, 7005, 7366, 7723, 8076, 8423, 8765, 9102, 9434,
	9760, 10080, 10394, 10702, 11003, 11297, 11585, 11866, 12140, 12406, 12665, 12916, 13160,
	13395, 13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978, 15137, 15286, 15426, 15557,
	15679, 15791, 15893, 15986, 16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379, 16384
};

// 8x8 pictures, two bits a pixel: 0 = see through, 1 = body, 2 = dark, 3 = eye / mark
static const JM_CONST uint16_t jmPicture[3][8] =
{
	{ 0x4141, 0x1554, 0x5AA5, 0x6BE9, 0x6BE9, 0x5AA5, 0x1554, 0x4141 },
	{ 0x0140, 0x1554, 0x1FF4, 0x1554, 0x1AA4, 0x1AA4, 0x1554, 0x1554 },
	{ 0x0000, 0x1554, 0x57D5, 0x57D5, 0x7FFD, 0x7FFD, 0x57D5, 0x57D5 }
};

JM_COLD static float jmSin(uint8_t a)
{
	int q = (a & 0x3F);
	int v = jmSine[((a & 0x40) ? (64 - q) : q)];

	return ((float)((a & 0x80) ? -v : v) / 16384.0f);
}

JM_COLD static void jmTurn(int steps)
{
	jm.angle = (uint8_t)(jm.angle + steps);
	jm.dx = jmSin((uint8_t)(jm.angle + 64));
	jm.dy = jmSin(jm.angle);
}

// What stands on a square: a wall number, -1 = nothing
JM_COLD static int jmWallAt(int x, int y)
{
	char c;

	if ((x < 0) || (y < 0) || (x >= JM_MAP) || (y >= JM_MAP))
	{
		return JM_WALL_A;
	}

	c = jmMap[jm.level][y][x];
	return ((c == '#') ? JM_WALL_A : ((c == '=') ? JM_WALL_B : ((c == 'E') ? ((jm.drones == 0U) ? JM_EXIT_OPEN : JM_EXIT_SHUT) : -1)));
}

JM_COLD static bool jmFree(float x, float y)
{
	return ((jmWallAt((int)(x - JM_RADIUS), (int)(y - JM_RADIUS)) < 0) && (jmWallAt((int)(x + JM_RADIUS), (int)(y - JM_RADIUS)) < 0) &&
			(jmWallAt((int)(x - JM_RADIUS), (int)(y + JM_RADIUS)) < 0) && (jmWallAt((int)(x + JM_RADIUS), (int)(y + JM_RADIUS)) < 0));
}

// Distance (in units of the direction's length) to the first wall
JM_COLD static float jmCast(float x, float y, float rx, float ry, int *wall, int *side)
{
	int mx = (int)x;
	int my = (int)y;
	int sx = ((rx < 0.0f) ? -1 : 1);
	int sy = ((ry < 0.0f) ? -1 : 1);
	float ddx = ((rx == 0.0f) ? 1000.0f : ((rx < 0.0f) ? (-1.0f / rx) : (1.0f / rx)));
	float ddy = ((ry == 0.0f) ? 1000.0f : ((ry < 0.0f) ? (-1.0f / ry) : (1.0f / ry)));
	float tx = (((rx < 0.0f) ? (x - (float)mx) : ((float)(mx + 1) - x)) * ddx);
	float ty = (((ry < 0.0f) ? (y - (float)my) : ((float)(my + 1) - y)) * ddy);

	for (int i = 0; i < (3 * JM_MAP); i++)
	{
		float t;

		if (tx < ty)
		{
			t = tx;
			tx += ddx;
			mx += sx;
			*side = 0;
		}
		else
		{
			t = ty;
			ty += ddy;
			my += sy;
			*side = 1;
		}

		*wall = jmWallAt(mx, my);
		if (*wall >= 0)
		{
			return ((t < 0.01f) ? 0.01f : t);
		}
	}

	*wall = JM_WALL_A;
	return (float)(3 * JM_MAP);
}

// Is there a clear line from the thing to the player?
JM_COLD static bool jmSees(const jmThing_t *t)
{
	int wall;
	int side;

	return (jmCast(t->x, t->y, (jm.x - t->x), (jm.y - t->y), &wall, &side) >= 1.0f);
}

JM_COLD static uint16_t jmShade(uint32_t rgb, int percent)
{
	uint32_t r = ((((rgb >> 16) & 0xFFU) * (uint32_t)percent) / 100U);
	uint32_t g = ((((rgb >> 8) & 0xFFU) * (uint32_t)percent) / 100U);
	uint32_t b = (((rgb & 0xFFU) * (uint32_t)percent) / 100U);

	return gameRGB((r << 16) | (g << 8) | b);
}

JM_COLD static void jmColours(void)
{
	static const JM_CONST uint32_t rgb[JM_WALLS] = { 0x6090C0U, 0xC09050U, 0xE03030U, 0x30E060U };

	for (int w = 0; w < JM_WALLS; w++)
	{
		for (int s = 0; s < 2; s++)
		{
			for (int d = 0; d < JM_SHADES; d++)
			{
				jm.wall[w][s][d] = jmShade(rgb[w], (((100 - (d * 17)) * ((s != 0) ? 7 : 10)) / 10));
			}
		}
	}

	jm.floor = gameRGB(0x2C2C28U);
	jm.ceiling = gameRGB(0x10141CU);
	jm.colour[0] = gameRGB(0xC040D0U);
	jm.colour[1] = gameRGB(0xFFE000U);
	jm.colour[2] = gameRGB(0x40C0FFU);
	jm.colour[3] = gameRGB(0xF0F0F0U);
}

JM_COLD static void jmLoadLevel(void)
{
	int n = 0;

	memset(jm.thing, 0, sizeof(jm.thing));
	jm.drones = 0;
	jm.fireWait = 0;
	jm.hit = 0;

	for (int y = 0; y < JM_MAP; y++)
	{
		for (int x = 0; x < JM_MAP; x++)
		{
			char c = jmMap[jm.level][y][x];
			uint8_t type = ((c == 'd') ? JM_DRONE : ((c == 'b') ? JM_BATTERY : ((c == 'm') ? JM_MEDKIT : JM_NONE)));

			if (c == 'P')
			{
				jm.x = ((float)x + 0.5f);
				jm.y = ((float)y + 0.5f);
			}

			if ((type != JM_NONE) && (n < JM_THINGS))
			{
				jmThing_t *t = &jm.thing[n++];

				t->x = ((float)x + 0.5f);
				t->y = ((float)y + 0.5f);
				t->type = type;
				t->wait = 20;
				if (type == JM_DRONE)
				{
					t->hp = (uint8_t)(2U + ((jm.round < 4U) ? jm.round : 4U));
					jm.drones++;
				}
			}
		}
	}

	jm.angle = 0;
	jmTurn(32);
}

JM_COLD static void jmNewGame(void)
{
	memset(&jm, 0, sizeof(jm));
	jm.health = JM_MAX_HEALTH;
	jm.ammo = 30;
	jmColours();
	jmLoadLevel();
}

JM_COLD static void jmMove(float forward, float sideways)
{
	float nx = (jm.x + (jm.dx * forward) - (jm.dy * sideways));
	float ny = (jm.y + (jm.dy * forward) + (jm.dx * sideways));

	// each way on its own: walking along a wall slides
	if (jmFree(nx, jm.y))
	{
		jm.x = nx;
	}
	if (jmFree(jm.x, ny))
	{
		jm.y = ny;
	}

	// walking into the open exit
	if ((jm.drones == 0U) && (forward > 0.0f) &&
			(jmWallAt((int)(jm.x + (jm.dx * 0.6f)), (int)(jm.y + (jm.dy * 0.6f))) == JM_EXIT_OPEN))
	{
		jm.score += (100U + jm.health);
		jm.level++;
		if (jm.level >= JM_LEVELS)
		{
			jm.level = 0;
			if (jm.round < 60U)
			{
				jm.round++;
			}
		}
		jm.held = 0;
		jmLoadLevel();
		gameBeep(MELODY_ACK_BEEP);
	}
}

JM_COLD static void jmFire(void)
{
	float best = 100.0f;
	jmThing_t *target = NULL;

	if ((jm.fireWait != 0U) || (jm.ammo == 0U))
	{
		return;
	}

	jm.ammo--;
	jm.fireWait = JM_FIRE_TICKS;

	for (int i = 0; i < JM_THINGS; i++)
	{
		jmThing_t *t = &jm.thing[i];
		float f = (((t->x - jm.x) * jm.dx) + ((t->y - jm.y) * jm.dy));// along the line of fire
		float s = (((t->y - jm.y) * jm.dx) - ((t->x - jm.x) * jm.dy));// beside it

		if ((t->type == JM_DRONE) && (f > JM_NEAR) && (f < best) && (s > -(0.3f + (0.03f * f))) && (s < (0.3f + (0.03f * f))) && jmSees(t))
		{
			best = f;
			target = t;
		}
	}

	if (target != NULL)
	{
		target->hurt = 3;
		target->hp--;
		if (target->hp == 0U)
		{
			// what is left of it can be picked up
			target->type = ((gameRand() & 1U) ? JM_BATTERY : JM_NONE);
			jm.drones--;
			jm.score += (10U * (uint32_t)(jm.round + 1U));
		}
	}

	gameBeep(MELODY_KEY_BEEP);
}

JM_COLD static void jmHurt(int amount)
{
	jm.hit = 4;
	if (jm.health > amount)
	{
		jm.health = (uint8_t)(jm.health - amount);
		return;
	}

	jm.health = 0;
	jm.newRecord = gameScoreSubmit(GAME_ID_JAMMER, jm.score);
	jm.state = GAME_STATE_GAME_OVER;
	gameBeep(MELODY_NACK_BEEP);
}

JM_COLD static void jmThings(void)
{
	for (int i = 0; i < JM_THINGS; i++)
	{
		jmThing_t *t = &jm.thing[i];
		float ex = (jm.x - t->x);
		float ey = (jm.y - t->y);
		float d2 = ((ex * ex) + (ey * ey));

		if (t->type == JM_NONE)
		{
			continue;
		}

		if (t->type != JM_DRONE)
		{
			if (d2 < 0.25f)
			{
				if ((t->type == JM_BATTERY) && (jm.ammo < JM_MAX_AMMO))
				{
					jm.ammo = (uint8_t)((jm.ammo > (JM_MAX_AMMO - 10)) ? JM_MAX_AMMO : (jm.ammo + 10));
					t->type = JM_NONE;
				}
				else if ((t->type == JM_MEDKIT) && (jm.health < JM_MAX_HEALTH))
				{
					jm.health = (uint8_t)((jm.health > (JM_MAX_HEALTH - 25)) ? JM_MAX_HEALTH : (jm.health + 25));
					t->type = JM_NONE;
				}
			}
			continue;
		}

		if (t->hurt != 0U)
		{
			t->hurt--;
		}
		if (t->wait != 0U)
		{
			t->wait--;
		}

		if ((d2 < 64.0f) && jmSees(t))
		{
			if (d2 > 1.4f)
			{
				float ax = ((ex < 0.0f) ? -ex : ex);
				float ay = ((ey < 0.0f) ? -ey : ey);
				float k = (0.035f / ((ax > ay) ? (ax + (ay * 0.4f)) : (ay + (ax * 0.4f))));

				if (jmFree((t->x + (ex * k)), t->y))
				{
					t->x += (ex * k);
				}
				if (jmFree(t->x, (t->y + (ey * k))))
				{
					t->y += (ey * k);
				}
			}

			if (t->wait == 0U)
			{
				t->wait = (uint8_t)(22U + (gameRand() % 18U));
				// the farther away the more often it misses
				if ((float)(gameRand() & 63U) > d2)
				{
					jmHurt(5 + ((jm.round < 5U) ? jm.round : 5));
					if (jm.state != GAME_STATE_RUNNING)
					{
						return;
					}
				}
			}
		}
	}

	// Out of ammunition: a shot is charged every now and then, so no level gets stuck
	if ((jm.ammo == 0U) && ((gameRand() % 40U) == 0U))
	{
		jm.ammo = 1;
	}
}

JM_COLD static void jmTick(void)
{
	float forward = 0.0f;
	float sideways = 0.0f;

	if (jm.fireWait != 0U)
	{
		jm.fireWait--;
	}
	if (jm.hit != 0U)
	{
		jm.hit--;
	}

	if (jm.held == '2')
	{
		forward = 0.13f;
	}
	else if (jm.held == '8')
	{
		forward = -0.10f;
	}
	else if (jm.held == '1')
	{
		sideways = -0.10f;
	}
	else if (jm.held == '3')
	{
		sideways = 0.10f;
	}
	else if (jm.held == '4')
	{
		jmTurn((jm.turning < 4U) ? -2 : -5);// slow at first, to aim
	}
	else if (jm.held == '6')
	{
		jmTurn((jm.turning < 4U) ? 2 : 5);
	}

	if ((forward != 0.0f) || (sideways != 0.0f))
	{
		jmMove(forward, sideways);
	}

	if ((jm.held != '4') && (jm.held != '6'))
	{
		jm.turning = 0;
	}
	else if (jm.turning < 4U)
	{
		jm.turning++;
	}

	if (jm.fireHeld || (jm.held == '5'))
	{
		jmFire();
	}

	jmThings();
}

JM_COLD static void jmDrawThing(uint16_t *buf, const jmThing_t *t)
{
	float ex = (t->x - jm.x);
	float ey = (t->y - jm.y);
	float f = ((ex * jm.dx) + (ey * jm.dy));
	float s = ((ey * jm.dx) - (ex * jm.dy));
	float size;
	int w;
	int top;
	int left;
	const uint16_t *pic = jmPicture[t->type - JM_DRONE];
	uint16_t body = ((t->hurt != 0U) ? jm.colour[3] : ((t->type == JM_DRONE) ? jm.colour[0] : ((t->type == JM_BATTERY) ? jm.colour[2] : jm.colour[3])));

	if ((f < JM_NEAR) || (s > (f + 1.0f)) || (s < -(f + 1.0f)))
	{
		return;
	}

	size = ((JM_SCALE * ((t->type == JM_DRONE) ? 0.6f : 0.35f)) / f);
	w = (int)((size > 300.0f) ? 300.0f : size);
	if (w < 2)
	{
		return;
	}

	// a column is two pixels
	left = ((JM_COLS / 2) + (int)((s / (f * JM_PLANE)) * (float)(JM_COLS / 2)) - (w / 4));
	// a drone hovers in the middle, the rest lies on the floor
	top = ((JM_VIEW_H / 2) + ((t->type == JM_DRONE) ? -(w / 2) : ((int)(JM_SCALE / (2.0f * f)) - w)));

	for (int c = 0; c < (w / 2); c++)
	{
		int col = (left + c);
		int bit = ((c * 8) / (w / 2));

		if ((col < 0) || (col >= JM_COLS) || (jm.depth[col] < f))
		{
			continue;
		}

		for (int r = ((top < 0) ? -top : 0); (r < w) && ((top + r) < JM_VIEW_H); r++)
		{
			int v = ((pic[(r * 8) / w] >> (14 - (2 * bit))) & 3);

			if (v != 0)
			{
				uint16_t colour = ((v == 1) ? body : ((v == 2) ? jm.ceiling : ((t->type == JM_MEDKIT) ? jm.wall[JM_EXIT_SHUT][0][0] : jm.colour[1])));
				uint16_t *p = &buf[((JM_VIEW_Y + top + r) * DISPLAY_SIZE_X) + (2 * col)];

				p[0] = colour;
				p[1] = colour;
			}
		}
	}
}

JM_COLD static void jmDrawView(void)
{
	uint16_t *buf = displayGetScreenBuffer();
	uint8_t order[JM_THINGS];
	float dist[JM_THINGS];
	int n = 0;

	for (int c = 0; c < JM_COLS; c++)
	{
		float k = (((((float)(2 * c) + 1.0f) / (float)JM_COLS) - 1.0f) * JM_PLANE);
		int wall;
		int side;
		float d = jmCast(jm.x, jm.y, (jm.dx - (jm.dy * k)), (jm.dy + (jm.dx * k)), &wall, &side);
		int h = ((d < 0.5f) ? (2 * JM_VIEW_H) : (int)(JM_SCALE / d));
		int y0 = ((JM_VIEW_H - h) / 2);
		int y1 = (y0 + h);
		int shade = (int)(d * 0.5f);
		uint16_t colour = jm.wall[wall][side][((shade >= JM_SHADES) ? (JM_SHADES - 1) : shade)];
		uint16_t *p = &buf[(JM_VIEW_Y * DISPLAY_SIZE_X) + (2 * c)];

		jm.depth[c] = d;

		for (int y = 0; y < JM_VIEW_H; y++)
		{
			uint16_t v = ((y < y0) ? jm.ceiling : ((y < y1) ? colour : jm.floor));

			p[0] = v;
			p[1] = v;
			p += DISPLAY_SIZE_X;
		}
	}

	// far to near
	for (int i = 0; i < JM_THINGS; i++)
	{
		const jmThing_t *t = &jm.thing[i];

		if (t->type != JM_NONE)
		{
			float ex = (t->x - jm.x);
			float ey = (t->y - jm.y);
			float d = ((ex * ex) + (ey * ey));
			int j = n++;

			while ((j > 0) && (dist[j - 1] < d))
			{
				dist[j] = dist[j - 1];
				order[j] = order[j - 1];
				j--;
			}
			dist[j] = d;
			order[j] = (uint8_t)i;
		}
	}

	for (int i = 0; i < n; i++)
	{
		jmDrawThing(buf, &jm.thing[order[i]]);
	}

	// the antenna the player holds, the flash and the sight
	gameSetColour(gameRGB(0x909090U));
	gameFillRectClipped(((DISPLAY_SIZE_X / 2) - 2), (DISPLAY_SIZE_Y - 26), 4, 26);
	gameSetColour(gameRGB(0x505860U));
	gameFillRectClipped(((DISPLAY_SIZE_X / 2) - 12), (DISPLAY_SIZE_Y - 18), 24, 3);
	gameFillRectClipped(((DISPLAY_SIZE_X / 2) - 18), (DISPLAY_SIZE_Y - 10), 36, 10);
	if (jm.fireWait > (JM_FIRE_TICKS - 3))
	{
		gameSetColour(jm.colour[1]);
		gameFillRectClipped(((DISPLAY_SIZE_X / 2) - 5), (DISPLAY_SIZE_Y - 34), 10, 9);
	}
	gameSetColour(jm.colour[3]);
	gameFillRectClipped(((DISPLAY_SIZE_X / 2) - 4), (JM_VIEW_Y + (JM_VIEW_H / 2)), 3, 1);
	gameFillRectClipped(((DISPLAY_SIZE_X / 2) + 1), (JM_VIEW_Y + (JM_VIEW_H / 2)), 3, 1);

	if (jm.hit != 0U)
	{
		gameSetColour(jm.wall[JM_EXIT_SHUT][0][0]);
		gameFillRectClipped(0, JM_VIEW_Y, DISPLAY_SIZE_X, 3);
		gameFillRectClipped(0, (DISPLAY_SIZE_Y - 3), DISPLAY_SIZE_X, 3);
		gameFillRectClipped(0, JM_VIEW_Y, 3, JM_VIEW_H);
		gameFillRectClipped((DISPLAY_SIZE_X - 3), JM_VIEW_Y, 3, JM_VIEW_H);
	}
}

JM_COLD static void jmDraw(void)
{
	char buf[32];

	gameSetColour(gamePal.background);
	displayFillRect(0, 0, DISPLAY_SIZE_X, GAME_HEADER_H, false);
	snprintf(buf, sizeof(buf), "L%u H%u A%u D%u", (unsigned)((jm.round * JM_LEVELS) + jm.level + 1), jm.health, jm.ammo, jm.drones);
	gameDrawHeader(buf, jm.score);
	jmDrawView();

	switch (jm.state)
	{
		case GAME_STATE_START:
			gameDrawPanel("JAMMER", "2/8 walk 4/6 turn 1/3", "5/SK1: fire   * Pause",
					GT("Yesil: Basla   Kirmizi: Geri", "Green: Start   Red: Back", "Verde: Jugar   Rojo: Atr\xE1s", "\xC7\xE5\xEB: \xD1\xF2\xE0\xF0\xF2 \xCA\xF0\xE0\xF1: \xCD\xE0\xE7\xE0\xE4", "Gr\xFCn: Start Rot: Zur\xFC""ck"), gamePal.accent);
			break;

		case GAME_STATE_PAUSED:
			gameDrawPanel(GT("DURAKLATILDI", "PAUSED", "PAUSA", "\xCF\xC0\xD3\xC7\xC0", "PAUSE"), NULL, GT("* veya Yesil: Devam", "* or Green: Resume", "* o Verde: Seguir", "* \xE8\xEB\xE8 \xC7\xE5\xEB: \xC4\xE0\xEB\xFC\xF8\xE5", "* oder Gr\xFCn: Weiter"), GT("Kirmizi: Cikis", "Red: Exit", "Rojo: Salir", "\xCA\xF0\xE0\xF1: \xC2\xFB\xF5\xEE\xE4", "Rot: Ende"), gamePal.warning);
			break;

		case GAME_STATE_GAME_OVER:
			{
				char b2[24];

				snprintf(buf, sizeof(buf), GT("Puan: %u", "Score: %u", "Puntos: %u", "\xCE\xF7\xEA\xE8: %u", "Punkte: %u"), (unsigned) jm.score);
				snprintf(b2, sizeof(b2), GT("Rekor: %u", "Best: %u", "M\xE1x: %u", "\xD0\xE5\xEA\xEE\xF0\xE4: %u", "Best: %u"), (unsigned) gameScoreGet(GAME_ID_JAMMER));
				gameDrawPanel((jm.newRecord ? GT("YENI REKOR", "NEW RECORD", "R\xC9""CORD!", "\xD0\xC5\xCA\xCE\xD0\xC4!", "REKORD!") : GT("OYUN BITTI", "GAME OVER", "FIN DEL JUEGO", "\xCA\xCE\xCD\xC5\xD6 \xC8\xC3\xD0\xDB", "GAME OVER")), buf, b2,
						GT("Yesil: Tekrar   Kirmizi: Cikis", "Green: Again   Red: Exit", "Verde: Otra  Rojo: Salir", "\xC7\xE5\xEB: \xC5\xF9\xB8  \xCA\xF0\xE0\xF1: \xC2\xFB\xF5\xEE\xE4", "Gr\xFCn: Neu  Rot: Ende"), (jm.newRecord ? gamePal.success : gamePal.danger));
			}
			break;

		case GAME_STATE_EXIT_CONFIRM:
			gameDrawPanel(GT("CIKIS", "EXIT", "SALIR", "\xC2\xDB\xD5\xCE\xC4", "ENDE"), GT("Oyundan cikilsin mi?", "Leave the game?", "Salir del juego?", "\xC2\xFB\xE9\xF2\xE8 \xE8\xE7 \xE8\xE3\xF0\xFB?", "Spiel verlassen?"), NULL, GT("Yesil: Evet   Kirmizi: Hayir", "Green: Yes   Red: No", "Verde: S\xED   Rojo: No", "\xC7\xE5\xEB: \xC4\xE0   \xCA\xF0\xE0\xF1: \xCD\xE5\xF2", "Gr\xFCn: Ja   Rot: Nein"), gamePal.warning);
			break;

		default:
			break;
	}

	displayRender();
}

JM_COLD static void jmSetState(uint8_t state, uint32_t now)
{
	jm.state = state;
	jm.held = 0;
	jm.fireHeld = false;
	jm.lastTick = now;
	jmDraw();
}

JM_COLD menuStatus_t menuGameJammer(uiEvent_t *ev, bool isFirstRun)
{
	if (isFirstRun)
	{
		gamePaletteBuild();
		gameScoresLoad();
		gameRandSeed();
		jmNewGame();
		jmSetState(GAME_STATE_START, ticksGetMillis());
		return MENU_STATUS_SUCCESS;
	}

	if (ev->hasEvent)
	{
		bool green = KEYCHECK_SHORTUP(ev->keys, KEY_GREEN);
		bool red = KEYCHECK_SHORTUP(ev->keys, KEY_RED);

		if (KEYCHECK_LONGDOWN(ev->keys, KEY_RED) && (KEYCHECK_LONGDOWN_REPEAT(ev->keys, KEY_RED) == false))
		{
			menuSystemPopPreviousMenu();
			return MENU_STATUS_SUCCESS;
		}

		if (jm.state != GAME_STATE_RUNNING)
		{
			bool confirm = (jm.state == GAME_STATE_EXIT_CONFIRM);

			if ((red && (confirm == false)) || (green && confirm))
			{
				menuSystemPopPreviousMenu();
			}
			else if (green || red || ((jm.state == GAME_STATE_PAUSED) && KEYCHECK_SHORTUP(ev->keys, KEY_STAR)))
			{
				if (jm.state == GAME_STATE_GAME_OVER)
				{
					jmNewGame();
				}
				jmSetState(GAME_STATE_RUNNING, ev->time);
			}
			return MENU_STATUS_SUCCESS;
		}

		if (red || KEYCHECK_SHORTUP(ev->keys, KEY_STAR))
		{
			jmSetState((red ? GAME_STATE_EXIT_CONFIRM : GAME_STATE_PAUSED), ev->time);
			return MENU_STATUS_SUCCESS;
		}

		jm.fireHeld = (BUTTONCHECK_DOWN(ev, BUTTON_SK1) != 0);

		if (KEYCHECK_SHORTUP(ev->keys, KEY_LEFT) || KEYCHECK_SHORTUP(ev->keys, KEY_RIGHT))
		{
			jmTurn((ev->keys.key == KEY_LEFT) ? -8 : 8);
		}
		else if (green)
		{
			jmFire();
		}
		else if ((ev->keys.key >= '1') && (ev->keys.key <= '8'))
		{
			jm.held = ((ev->keys.event & KEY_MOD_UP) ? 0 : ev->keys.key);
		}
	}

	if ((jm.state == GAME_STATE_RUNNING) && ((uint32_t)(ev->time - jm.lastTick) >= JM_TICK_MS))
	{
		jm.lastTick = ev->time;
		jmTick();
		jmDraw();
	}

	return MENU_STATUS_SUCCESS;
}

#endif
