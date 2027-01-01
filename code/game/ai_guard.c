/*
===========================================================================
Guarding the bank

What Bank Robbery bots do on the defenders' side. At map load this works out
the ways the robbers might take, from where they start to each vault and from
there to each way out, and a few hundred spots to watch them from. In a round
the defenders share out such spots, so that the likely ways are covered.

They know only what one of them sees or hears. That one tells the others, who
know it a moment later, and then they think ahead: once the gold is gone,
each makes for a spot on the way to one of the exits where it can be before
the gold is.

Walking is ai_rob.c's, fighting the generic AI nodes'.

Released under the GNU General Public License, version 2 or later.
===========================================================================
*/

#include "g_local.h"
#include "../botlib/botlib.h"
#include "../botlib/be_aas.h"
#include "../botlib/be_ea.h"
#include "../botlib/be_ai_char.h"
#include "../botlib/be_ai_chat.h"
#include "../botlib/be_ai_gen.h"
#include "../botlib/be_ai_goal.h"
#include "../botlib/be_ai_move.h"
#include "../botlib/be_ai_weap.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_br.h"
#include "ai_nav.h"

#define GUARD_VAULTS	4
#define GUARD_EXITS		6
#define GUARD_ROUTES	40
#define GUARD_STEPS		160		// points to a route
#define GUARD_POINTS	2048	// of all routes together
#define GUARD_SPOTS		300
#define GUARD_BREACH	1200	// what the robbers need for a door, as in ai_rob.c
#define GUARD_SIGHT		2500.0f	// how far off a defender makes out a robber
#define GUARD_HEAR_BLAST 3500.0f
#define GUARD_EARSHOT	800.0f	// of a robber
#define GUARD_SAMPLES	8		// sightings remembered per robber
#define GUARD_NEWS		16
#define GUARD_WATCH		5		// points a guard looks at in turn

// a way the robbers might go
typedef struct {
	int		vault;
	int		exit;			// -1: to the vault, else from it to that one
	int		num;
	short	point[GUARD_STEPS];
	int		time[GUARD_STEPS];	// since its start, hundredths of a second
	float	usual;			// how likely by its length
	float	weight;			// and with what was seen in earlier rounds
} guardRoute_t;

typedef struct {
	int		node;
	float	open;			// how much of it is exposed, 0 to 1
	byte	sees[GUARD_POINTS / 8];
} guardSpot_t;

// a robber was here
typedef struct {
	float		time;
	int			by;			// who noticed
	int			node;
	vec3_t		pos;
	qboolean	gold;
} guardSample_t;

enum {
	GOLD_SAFE,
	GOLD_LOOSE,				// there for the taking
	GOLD_TAKEN
};

// what became of the gold
typedef struct {
	float		time;
	byte		knows[MAX_CLIENTS];	// without being told
	int			state;
	int			vault;		// whose gold
	int			client;		// who has it, or -1
	int			node;		// where
	vec3_t		pos;
} guardNews_t;

enum {
	GUARD_NONE,
	GUARD_POST,				// waiting for them
	GUARD_LOOK,				// seeing where one of them went
	GUARD_HELP,				// a mate has found them
	GUARD_GOLD,				// by the gold
	GUARD_CUTOFF			// on the way out
};

static const char *guard_roles[] = { "none", "post", "look", "help", "gold", "cutoff" };

typedef struct {
	int			role;
	int			node;		// where to be
	int			exit;		// for which way out
	int			spot;
	vec3_t		about;		// what that's for
	float		decide;		// when to think again
	float		repost;
	float		newsTime;	// of the news it acted on
	qboolean	there;
	qboolean	posted;		// has been at one of them
	int			numWatch;
	vec3_t		watch[GUARD_WATCH];
	int			watching;
	float		watchUntil;
	float		pathTime;	// when to find the way anew
	vec3_t		onPos;		// to tell when it doesn't get on
	float		onTime;
	float		senseTime;
	float		lastOwn;	// last saw or heard one of them
	qboolean	goAfter;	// them, once out of sight
	qboolean	goAfterSet;
	float		saidDebug;
} guardBot_t;

static struct {
	qboolean		valid;
	int				levelStart;
	int				round;
	int				numVaults;
	int				money[GUARD_VAULTS];
	int				vaultNode[GUARD_VAULTS];
	vec3_t			vaultPos[GUARD_VAULTS];
	float			vaultUsed[GUARD_VAULTS];	// how often they went for it
	qboolean		open[GUARD_VAULTS];
	float			openTime[GUARD_VAULTS];
	int				numExits;
	vec3_t			exitPos[GUARD_EXITS];
	int				numExitGoals[GUARD_EXITS];
	navGoal_t		exitGoals[GUARD_EXITS][256];
	int				refresh;					// exit to bring up to date next
	unsigned short	toExit[GUARD_EXITS][NAV_MAX_NODES];
	int				numRoutes;
	guardRoute_t	routes[GUARD_ROUTES];
	int				numPoints;
	vec3_t			points[GUARD_POINTS];
	int				pointNode[GUARD_POINTS];
	float			seen[GUARD_POINTS];			// robbers there, in earlier rounds too
	int				numSpots;
	guardSpot_t		spots[GUARD_SPOTS];
	guardSample_t	samples[MAX_CLIENTS][GUARD_SAMPLES];
	int				numSamples[MAX_CLIENTS];	// ever this round; the last of them are kept
	guardNews_t		news[GUARD_NEWS];
	int				numNews;
	guardBot_t		bots[MAX_CLIENTS];
	int				thought;					// when one of them last did, as it takes a while
	float			sayTime;					// not before then
	float			saidTime[8];
} guard;

static unsigned short guard_time[NAV_MAX_NODES];
static byte guard_bias[NAV_MAX_NODES];

extern bot_state_t *botstates[MAX_CLIENTS];

/*
==================
The ways they might go
==================
*/

static void Guard_Eye( int node, vec3_t out ) {
	Nav_NodeOrigin( node, out );
	out[2] += DEFAULT_VIEWHEIGHT;
}

static qboolean Guard_Sees( const vec3_t eye, const vec3_t at ) {
	trace_t tr;

	trap_Trace( &tr, eye, NULL, NULL, at, ENTITYNUM_NONE, CONTENTS_SOLID );
	return tr.fraction >= 1.0f && !tr.startsolid;
}

// the point of a route there, shared with others that come by
static int Guard_Point( int node ) {
	vec3_t p;
	int i;

	Nav_NodeOrigin( node, p );
	for ( i = 0; i < guard.numPoints; i++ ) {
		if ( DistanceSquared( p, guard.points[i] ) < Square( 40 ) ) {
			return i;
		}
	}
	if ( guard.numPoints == GUARD_POINTS ) {
		return -1;
	}
	VectorCopy( p, guard.points[i] );
	guard.pointNode[i] = node;
	guard.seen[i] = 0;
	return guard.numPoints++;
}

static void Guard_AddRoute( int vault, int exit, const int *path, int num, const unsigned short *time, int total ) {
	guardRoute_t *r;
	int i, step, last = -1;

	if ( guard.numRoutes == GUARD_ROUTES || num < 8 ) {
		return;
	}
	r = &guard.routes[guard.numRoutes];
	memset( r, 0, sizeof( *r ) );
	r->vault = vault;
	r->exit = exit;
	step = MAX( 4, num / ( GUARD_STEPS - 2 ) + 1 );
	for ( i = 0; i < num && r->num < GUARD_STEPS; i += step ) {
		int p = Guard_Point( path[i] );
		if ( p < 0 || p == last ) {
			continue;
		}
		last = p;
		r->point[r->num] = p;
		r->time[r->num] = time[path[i]];
		r->num++;
	}
	r->usual = total;
	if ( r->num > 4 ) {
		guard.numRoutes++;
	}
}

// makes the next way keep off this one, apart from its ends
static void Guard_KeepOff( const int *path, int num ) {
	static int list[1024];
	vec3_t p, a, b, mins, maxs;
	int i, j, n;

	Nav_NodeOrigin( path[0], a );
	Nav_NodeOrigin( path[num - 1], b );
	for ( i = 0; i < num; i += 4 ) {
		Nav_NodeOrigin( path[i], p );
		if ( Distance( p, a ) < 300 || Distance( p, b ) < 300 ) {
			continue;
		}
		VectorSet( mins, p[0] - 110, p[1] - 110, p[2] - 50 );
		VectorSet( maxs, p[0] + 110, p[1] + 110, p[2] + 50 );
		n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
		for ( j = 0; j < n; j++ ) {
			guard_bias[list[j]] = 7;
		}
	}
}

static int Guard_SpawnNode( const char *classname ) {
	gentity_t *ent = NULL;
	int node;

	while ( ( ent = G_Find( ent, FOFS( classname ), classname ) ) != NULL ) {
		if ( !( ent->flags & FL_NO_BOTS ) && ( node = Nav_NodeAt( ent->s.origin, ENTITYNUM_NONE ) ) >= 0 ) {
			return node;
		}
	}
	return -1;
}

static void Guard_FindExits( void ) {
	const navGoal_t *goals;
	int i, j, n = Rob_Escapes( &goals );

	guard.numExits = 0;
	for ( i = 0; i < n; i++ ) {
		float best = 1e9f;
		int at = 0;
		vec3_t p;

		Nav_NodeOrigin( goals[i].node, p );
		for ( j = 0; j < guard.numExits; j++ ) {
			if ( Distance( p, guard.exitPos[j] ) < best ) {
				best = Distance( p, guard.exitPos[j] );
				at = j;
			}
		}
		if ( best > 400 && guard.numExits < GUARD_EXITS ) {
			at = guard.numExits++;
			VectorCopy( p, guard.exitPos[at] );
			guard.numExitGoals[at] = 0;
		}
		if ( guard.numExitGoals[at] < ARRAY_LEN( guard.exitGoals[0] ) ) {
			guard.exitGoals[at][guard.numExitGoals[at]++] = goals[i];
		}
	}
}

static void Guard_FindRoutes( int start ) {
	static int path[8192];
	navGoal_t from;
	int v, e, k, i, n;

	guard.numRoutes = guard.numPoints = 0;
	for ( v = 0; v < guard.numVaults; v++ ) {
		const navGoal_t *goals;
		int num, best = -1;

		Rob_VaultGoals( v, &goals, &num );
		memset( guard_bias, 0, sizeof( guard_bias ) );
		for ( k = 0; k < 3; k++ ) {
			from.node = start;
			from.cost = 0;
			Nav_Bias( k ? guard_bias : NULL );
			Nav_Fill( guard_time, &from, 1, qtrue, GUARD_BREACH, NAV_FAR );
			best = -1;
			for ( i = 0; i < num; i++ ) {
				if ( guard_time[goals[i].node] < NAV_FAR &&
					( best < 0 || guard_time[goals[i].node] < guard_time[best] ) ) {
					best = goals[i].node;
				}
			}
			if ( best < 0 ) {
				break;
			}
			if ( !k ) {
				guard.vaultNode[v] = best;
			}
			n = Nav_PathTo( guard_time, best, GUARD_BREACH, path, ARRAY_LEN( path ) );
			Guard_AddRoute( v, -1, path, n, guard_time, guard_time[best] );
			Guard_KeepOff( path, n );
		}
		if ( guard.vaultNode[v] < 0 ) {
			continue;
		}
		memset( guard_bias, 0, sizeof( guard_bias ) );
		for ( k = 0; k < 2; k++ ) {
			from.node = guard.vaultNode[v];
			from.cost = 0;
			Nav_Bias( k ? guard_bias : NULL );
			Nav_Fill( guard_time, &from, 1, qtrue, GUARD_BREACH, NAV_FAR );
			for ( e = 0; e < guard.numExits; e++ ) {
				best = -1;
				for ( i = 0; i < guard.numExitGoals[e]; i++ ) {
					int node = guard.exitGoals[e][i].node;
					if ( guard_time[node] < NAV_FAR && ( best < 0 || guard_time[node] < guard_time[best] ) ) {
						best = node;
					}
				}
				if ( best < 0 ) {
					continue;
				}
				n = Nav_PathTo( guard_time, best, GUARD_BREACH, path, ARRAY_LEN( path ) );
				Guard_AddRoute( v, e, path, n, guard_time, guard_time[best] );
				Guard_KeepOff( path, n );
			}
		}
	}
	Nav_Bias( NULL );
	// how likely each is, by how much longer it takes than the shortest
	for ( i = 0; i < guard.numRoutes; i++ ) {
		guardRoute_t *r = &guard.routes[i];
		r->weight = 1e9f;
		for ( k = 0; k < guard.numRoutes; k++ ) {
			guardRoute_t *o = &guard.routes[k];
			if ( o->vault == r->vault && ( o->exit < 0 ) == ( r->exit < 0 ) ) {
				r->weight = MIN( r->weight, o->usual );
			}
		}
	}
	for ( i = 0; i < guard.numRoutes; i++ ) {
		guardRoute_t *r = &guard.routes[i];
		r->usual = exp( -( r->usual - r->weight ) / ( 0.3f * r->weight + 200 ) );
	}
}

// spots within sight of those ways that the defenders can get to
static void Guard_FindSpots( int start ) {
	navGoal_t from;
	int i, tries;

	guard.numSpots = 0;
	if ( start < 0 || !guard.numPoints ) {
		return;
	}
	from.node = start;
	from.cost = 0;
	Nav_Fill( guard_time, &from, 1, qtrue, NAV_FAR, NAV_FAR );
	for ( tries = 0; tries < GUARD_SPOTS * 12 && guard.numSpots < GUARD_SPOTS; tries++ ) {
		static int list[4096];
		guardSpot_t *s = &guard.spots[guard.numSpots];
		vec3_t p, mins, maxs, eye, to;
		int n, node, count = 0;

		VectorCopy( guard.points[rand() % guard.numPoints], p );
		p[0] += crandom() * 700;
		p[1] += crandom() * 700;
		VectorSet( mins, p[0] - 60, p[1] - 60, p[2] - 200 );
		VectorSet( maxs, p[0] + 60, p[1] + 60, p[2] + 260 );
		n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
		if ( !n ) {
			continue;
		}
		node = list[rand() % n];
		Nav_NodeOrigin( node, p );
		if ( guard_time[node] >= NAV_FAR || Nav_Risky( node ) || Nav_Deep( p ) || Nav_HatchAt( p ) != ENTITYNUM_NONE ) {
			continue;
		}
		for ( i = 0; i < guard.numSpots; i++ ) {
			vec3_t q;
			Nav_NodeOrigin( guard.spots[i].node, q );
			if ( Distance( p, q ) < 70 ) {
				break;
			}
		}
		if ( i < guard.numSpots ) {
			continue;
		}
		Guard_Eye( node, eye );
		memset( s, 0, sizeof( *s ) );
		s->node = node;
		for ( i = 0; i < guard.numPoints; i++ ) {
			float d = DistanceSquared( eye, guard.points[i] );
			if ( d < Square( 120 ) || d > Square( 1300 ) ) {
				continue;
			}
			VectorCopy( guard.points[i], to );
			to[2] += 16;
			if ( Guard_Sees( eye, to ) ) {
				s->sees[i >> 3] |= 1 << ( i & 7 );
				count++;
			}
		}
		if ( count < 4 ) {
			continue;
		}
		for ( i = 0; i < 12; i++ ) {
			VectorSet( to, eye[0] + cos( i * M_PI / 6 ) * 160, eye[1] + sin( i * M_PI / 6 ) * 160, eye[2] );
			s->open += Guard_Sees( eye, to ) ? 1.0f / 12 : 0;
		}
		guard.numSpots++;
	}
}

static void Guard_FillExit( int e ) {
	Nav_Fill( guard.toExit[e], guard.exitGoals[e], guard.numExitGoals[e], qfalse, GUARD_BREACH, NAV_FAR );
}

/*
Has the ways worked out before the players are in
*/
void Guard_Prepare( void ) {
	int i, start = trap_Milliseconds(), robbers, defenders;

	if ( guard.levelStart == level.startTime + 1 || !Rob_Valid() ) {
		return;
	}
	memset( &guard, 0, sizeof( guard ) );
	guard.levelStart = level.startTime + 1;
	guard.round = -1;
	// the robbers start on the same side whichever team they are, see
	// SelectRandomTeamSpawnPoint
	robbers = Guard_SpawnNode( "team_CTF_blueplayer" );
	defenders = Guard_SpawnNode( "team_CTF_redplayer" );
	guard.numVaults = MIN( Rob_Vaults(), GUARD_VAULTS );
	if ( robbers < 0 || defenders < 0 || !guard.numVaults ) {
		return;
	}
	for ( i = 0; i < guard.numVaults; i++ ) {
		const navGoal_t *goals;
		int num;
		guard.money[i] = Rob_VaultGoals( i, &goals, &num );
		VectorCopy( g_entities[guard.money[i]].r.currentOrigin, guard.vaultPos[i] );
		guard.vaultNode[i] = -1;
	}
	Guard_FindExits();
	Guard_FindRoutes( robbers );
	Guard_FindSpots( defenders );
	for ( i = 0; i < guard.numExits; i++ ) {
		Guard_FillExit( i );
	}
	guard.refresh = guard.numExits;
	guard.valid = guard.numRoutes && guard.numSpots && guard.numExits;
	if ( bot_br_debug.integer ) {
		G_Printf( "GUARD %s: %d vaults, %d exits, %d ways with %d points, %d spots, %d ms\n", guard.valid ? "ready" : "no good",
			guard.numVaults, guard.numExits, guard.numRoutes, guard.numPoints, guard.numSpots, trap_Milliseconds() - start );
	}
}

qboolean Guard_Valid( void ) {
	return guard.valid && guard.levelStart == level.startTime + 1 && Rob_Valid();
}

/*
==================
What they know
==================
*/

static qboolean Guard_IsGuard( bot_state_t *bs ) {
	return bs && bs->inuse && !BotBR_IsRobber( bs ) && BotBR_Playing( bs );
}

// 0 for easy bots, 1 for hard ones
static float Guard_Sharp( bot_state_t *bs ) {
	return Com_Clamp( 0, 1, ( bs->settings.skill - 1 ) / 3 );
}

// easy ones don't always listen to the others; for all of a round
static qboolean Guard_Listens( bot_state_t *bs ) {
	return ( bs->br_planSeed & 255 ) < 256 * ( 0.25f + 0.75f * Guard_Sharp( bs ) );
}

// how long it takes for what somebody says to sink in
static float Guard_Delay( bot_state_t *bs ) {
	return Com_Clamp( 0.5f, 4.5f, 5.0f - 0.95f * bs->settings.skill );
}

// nth last place this bot knows a robber was at; NULL for none
static guardSample_t *Guard_Sample( bot_state_t *bs, int robber, int nth ) {
	int i, n = guard.numSamples[robber];

	for ( i = n - 1; i >= MAX( 0, n - GUARD_SAMPLES ); i-- ) {
		guardSample_t *s = &guard.samples[robber][i % GUARD_SAMPLES];
		if ( ( s->by == bs->client || ( Guard_Listens( bs ) && s->time + Guard_Delay( bs ) <= FloatTime() ) ) && nth-- == 0 ) {
			return s;
		}
	}
	return NULL;
}

// the last this bot knows of the gold; NULL when it's safe as far as it does
static guardNews_t *Guard_GoldNews( bot_state_t *bs ) {
	int i;

	for ( i = guard.numNews - 1; i >= MAX( 0, guard.numNews - GUARD_NEWS ); i-- ) {
		guardNews_t *n = &guard.news[i % GUARD_NEWS];
		if ( n->knows[bs->client] || ( Guard_Listens( bs ) && n->time + Guard_Delay( bs ) <= FloatTime() ) ) {
			return n->state == GOLD_SAFE ? NULL : n;
		}
	}
	return NULL;
}

enum {
	SAY_ROBBERS,
	SAY_BLAST,
	SAY_TAKEN,
	SAY_DROPPED,
	SAY_GONE
};

/*
In the team chat too, for the people on the team
*/
static void Guard_Say( bot_state_t *bs, int what ) {
	static const char *lines[][3] = {
		{ "I see 'em, they're coming this way!", "Here they come!", "Robbers over here!" },
		{ "They're blowing the bank open!", "That was the vault! Get to the bank!", "They're into the vault!" },
		{ "They've got the gold! Cut 'em off!", "There goes the gold! Head 'em off!", "I see the gold, they're running with it!" },
		{ "The gold's on the ground here, guard it!", "They dropped the gold! Don't let 'em get it!", "Gold's down! Cover it!" },
		{ "The gold's gone! Watch the ways out!", "Bank's been robbed! Cut 'em off!", "The gold's gone, get after 'em!" }
	};
	static const float again[] = { 20, 15, 12, 12, 15 };
	char text[MAX_SAY_TEXT];
	int i, team = g_entities[bs->client].client->sess.sessionTeam;

	if ( !bot_br_talk.integer || guard.sayTime > FloatTime() || guard.saidTime[what] > FloatTime() ) {
		return;
	}
	for ( i = 0; i < level.maxclients; i++ ) {
		if ( g_entities[i].inuse && level.clients[i].pers.connected == CON_CONNECTED &&
			!( g_entities[i].r.svFlags & SVF_BOT ) && level.clients[i].sess.sessionTeam == team ) {
			break;
		}
	}
	if ( i == level.maxclients ) {
		return;
	}
	guard.sayTime = FloatTime() + 2.5f;
	guard.saidTime[what] = FloatTime() + again[what];
	Q_strncpyz( text, lines[what][rand() % 3], sizeof( text ) );
	trap_EA_SayTeam( bs->client, text );
}

static guardNews_t *Guard_News( int state, int vault, int client, const vec3_t pos, int node, float time, int by ) {
	guardNews_t *n = &guard.news[guard.numNews % GUARD_NEWS];

	memset( n, 0, sizeof( *n ) );
	n->state = state;
	n->vault = vault;
	n->client = client;
	n->node = node;
	n->time = time;
	VectorCopy( pos, n->pos );
	if ( by >= 0 ) {
		n->knows[by] = 1;
	}
	guard.numNews++;
	if ( bot_br_debug.integer ) {
		G_Printf( "GUARDNEWS t=%.1f by %d: gold %s client %d at (%.0f %.0f %.0f)\n", FloatTime(), by,
			state == GOLD_LOOSE ? "loose" : state == GOLD_TAKEN ? "taken" : "safe", client, pos[0], pos[1], pos[2] );
	}
	return n;
}

// the gold that somebody dropped
static gentity_t *Guard_Dropped( void ) {
	int i;

	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->r.linked && ent->classname && ( ent->flags & FL_DROPPED_ITEM ) &&
			!( ent->r.svFlags & SVF_NOCLIENT ) && !Q_stricmp( ent->classname, "item_money" ) ) {
			return ent;
		}
	}
	return NULL;
}

static qboolean Guard_GoldInVault( int v ) {
	gentity_t *ent = &g_entities[guard.money[v]];

	return ent->inuse && ent->r.linked && !( ent->r.svFlags & SVF_NOCLIENT ) &&
		Distance( ent->r.currentOrigin, guard.vaultPos[v] ) < 8;
}

// looking at it?
static qboolean Guard_InView( bot_state_t *bs, const vec3_t at, float range ) {
	vec3_t dir, angles, to;

	VectorCopy( at, to );
	to[2] += 8;
	VectorSubtract( to, bs->eye, dir );
	if ( VectorLength( dir ) > range ) {
		return qfalse;
	}
	vectoangles( dir, angles );
	return InFieldOfVision( bs->viewangles, 110, angles ) && Guard_Sees( bs->eye, to );
}

static void Guard_Noticed( bot_state_t *bs, int robber, const vec3_t pos, qboolean seen ) {
	int n = guard.numSamples[robber], i, best = -1;
	guardSample_t *s = n ? &guard.samples[robber][( n - 1 ) % GUARD_SAMPLES] : NULL;
	qboolean gold = seen && level.clients[robber].ps.powerups[PW_GOLD];
	float bestDist = Square( 200 );

	guard.bots[bs->client].lastOwn = FloatTime();
	// often enough to tell which way it's going
	if ( s && FloatTime() - s->time < 0.5f && ( s->gold || !gold ) ) {
		return;
	}
	s = &guard.samples[robber][n % GUARD_SAMPLES];
	s->time = FloatTime();
	s->by = bs->client;
	s->gold = gold;
	VectorCopy( pos, s->pos );
	s->node = Nav_NodeAt( pos, robber );
	guard.numSamples[robber]++;
	for ( i = 0; i < guard.numPoints; i++ ) {
		float d = DistanceSquared( pos, guard.points[i] );
		if ( d < bestDist ) {
			bestDist = d;
			best = i;
		}
	}
	if ( best >= 0 ) {
		guard.seen[best] += 1;
	}
	if ( gold ) {
		int v = 0;
		for ( i = 0; i < guard.numVaults; i++ ) {
			if ( !Guard_GoldInVault( i ) ) {
				v = i;
			}
		}
		if ( s->node >= 0 ) {
			Guard_News( GOLD_TAKEN, v, robber, pos, s->node, FloatTime(), bs->client );
		}
		Guard_Say( bs, SAY_TAKEN );
	} else if ( seen && !Guard_GoldNews( bs ) ) {
		Guard_Say( bs, SAY_ROBBERS );
	}
}

static void Guard_Sense( bot_state_t *bs ) {
	guardBot_t *b = &guard.bots[bs->client];
	guardNews_t *news;
	gentity_t *gold;
	int i;

	if ( b->senseTime > FloatTime() ) {
		return;
	}
	b->senseTime = FloatTime() + 0.25f;
	for ( i = 0; i < level.maxclients; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->client || ent->client->pers.connected != CON_CONNECTED || ent->health <= 0 ||
			ent->client->sess.sessionTeam >= TEAM_SPECTATOR || ent->client->sess.sessionTeam != g_robteam ||
			ent->client->ps.stats[STAT_HEALTH] <= 0 ||
			Distance( ent->r.currentOrigin, bs->origin ) > GUARD_SIGHT || ( ent->flags & FL_NOTARGET ) ) {
			continue;
		}
		// a bot in a fight keeps its eyes on the other
		if ( BotEntityVisible( bs->entitynum, bs->eye, bs->viewangles, bs->enemy == i ? 360 : 110, i ) > 0 ) {
			Guard_Noticed( bs, i, ent->r.currentOrigin, qtrue );
		}
	}
	i = bs->heard_target;
	if ( bs->heard_until > FloatTime() && i >= 0 && i < MAX_CLIENTS && FloatTime() - b->lastOwn > 0.5f ) {
		Guard_Noticed( bs, i, bs->heard_position, qfalse );
	}

	// and the gold
	news = Guard_GoldNews( bs );
	gold = Guard_Dropped();
	if ( gold && Guard_InView( bs, gold->r.currentOrigin, 2000 ) ) {
		if ( !news || news->state != GOLD_LOOSE || Distance( news->pos, gold->r.currentOrigin ) > 48 ) {
			int node = Nav_NodeAt( gold->r.currentOrigin, ENTITYNUM_NONE );
			if ( node >= 0 ) {
				Guard_News( GOLD_LOOSE, news ? news->vault : 0, -1, gold->r.currentOrigin, node, FloatTime(), bs->client );
				Guard_Say( bs, SAY_DROPPED );
			}
		}
		return;
	}
	// it was lying there
	if ( news && news->state == GOLD_LOOSE && Guard_InView( bs, news->pos, 1500 ) &&
		!( gold && Distance( gold->r.currentOrigin, news->pos ) < 64 ) &&
		!( Guard_GoldInVault( news->vault ) && Distance( guard.vaultPos[news->vault], news->pos ) < 64 ) ) {
		Guard_News( GOLD_TAKEN, news->vault, -1, news->pos, news->node, MAX( news->time, FloatTime() - 1.5f ), bs->client );
		Guard_Say( bs, SAY_GONE );
		return;
	}
	if ( !news ) {
		for ( i = 0; i < guard.numVaults; i++ ) {
			if ( !Guard_GoldInVault( i ) && guard.vaultNode[i] >= 0 && Guard_InView( bs, guard.vaultPos[i], 1500 ) ) {
				Guard_News( GOLD_TAKEN, i, -1, guard.vaultPos[i], guard.vaultNode[i], FloatTime() - 3, bs->client );
				Guard_Say( bs, SAY_GONE );
				return;
			}
		}
	}
}

/*
Once a frame is enough: what all can hear or read
*/
static void Guard_Update( void ) {
	static int frame;
	int i, j;

	if ( frame == level.time ) {
		return;
	}
	frame = level.time;
	if ( guard.round != g_roundstarttime ) {
		float total = 1;

		guard.round = g_roundstarttime;
		// they learn where the robbers like to go
		for ( i = 0; i < guard.numPoints; i++ ) {
			guard.seen[i] *= 0.7f;
			total += guard.seen[i];
		}
		for ( i = 0; i < guard.numVaults; i++ ) {
			guard.vaultUsed[i] *= 0.7f;
			guard.open[i] = BotBR_VaultIsOpen( guard.money[i] );
			guard.openTime[i] = 0;
		}
		for ( i = 0; i < guard.numRoutes; i++ ) {
			guardRoute_t *r = &guard.routes[i];
			float seen = 0;
			for ( j = 0; j < r->num; j++ ) {
				seen += guard.seen[r->point[j]];
			}
			r->weight = r->usual * ( 1 + 3 * seen / total ) * ( 1 + guard.vaultUsed[r->vault] );
		}
		memset( guard.numSamples, 0, sizeof( guard.numSamples ) );
		memset( guard.bots, 0, sizeof( guard.bots ) );
		memset( guard.saidTime, 0, sizeof( guard.saidTime ) );
		guard.sayTime = 0;
		guard.numNews = 0;
		guard.refresh = 0;
	}
	if ( guard.refresh < guard.numExits && !Nav_Busy() ) {
		Guard_FillExit( guard.refresh++ );
	}
	for ( i = 0; i < guard.numVaults; i++ ) {
		guardNews_t *n = NULL;
		if ( guard.open[i] || !BotBR_VaultIsOpen( guard.money[i] ) ) {
			continue;
		}
		guard.open[i] = qtrue;
		guard.openTime[i] = FloatTime();
		guard.vaultUsed[i] += 1;
		guard.refresh = 0;
		// that can be heard from afar
		for ( j = 0; j < level.maxclients; j++ ) {
			if ( !Guard_IsGuard( botstates[j] ) || guard.vaultNode[i] < 0 ||
				Distance( botstates[j]->origin, guard.vaultPos[i] ) > GUARD_HEAR_BLAST ) {
				continue;
			}
			if ( !n ) {
				n = Guard_News( GOLD_LOOSE, i, -1, guard.vaultPos[i], guard.vaultNode[i], FloatTime(), j );
				Guard_Say( botstates[j], SAY_BLAST );
			}
			n->knows[j] = 1;
		}
	}
	// that one with the gold is dead, all can read
	if ( guard.numNews ) {
		guardNews_t *n = &guard.news[( guard.numNews - 1 ) % GUARD_NEWS];
		if ( n->state == GOLD_TAKEN && n->client >= 0 && level.clients[n->client].ps.stats[STAT_HEALTH] <= 0 ) {
			gentity_t *gold = Guard_Dropped();
			float time = n->time;
			vec3_t pos;
			int node = n->node;
			VectorCopy( n->pos, pos );
			if ( gold && Distance( gold->r.currentOrigin, pos ) < 700 && FloatTime() - time < 5 &&
				( j = Nav_NodeAt( gold->r.currentOrigin, ENTITYNUM_NONE ) ) >= 0 ) {
				VectorCopy( gold->r.currentOrigin, pos );
				node = j;
			}
			Guard_News( GOLD_LOOSE, n->vault, -1, pos, node, FloatTime(), -1 );
		}
	}
}

/*
==================
Where to go
==================
*/

// times from where the bot is to everywhere, as far as until
static qboolean Guard_Reach( bot_state_t *bs, int until ) {
	navGoal_t from;

	from.node = Rob_Node( bs );
	from.cost = 0;
	if ( from.node < 0 ) {
		return qfalse;
	}
	Nav_Fill( guard_time, &from, 1, qtrue, NAV_FAR, until );
	return qtrue;
}

// guard_time has to be for this bot
static void Guard_GoTo( bot_state_t *bs, int role, int node, const vec3_t about ) {
	guardBot_t *b = &guard.bots[bs->client];
	vec3_t p;

	if ( b->node != node || b->role != role || !b->there ) {
		b->there = qfalse;
		b->onTime = FloatTime();
		b->numWatch = 0;
		Rob_SetPath( bs, guard_time, node );
		b->pathTime = FloatTime() + 1;
	}
	b->role = role;
	b->node = node;
	VectorCopy( about, b->about );
	Nav_NodeOrigin( node, p );
	VectorCopy( p, bs->br_goal );
}

// how many others do this, for that exit; exit -1: whichever
static int Guard_Count( bot_state_t *bs, int role, int exit ) {
	int i, n = 0;

	for ( i = 0; i < level.maxclients; i++ ) {
		if ( i != bs->client && Guard_IsGuard( botstates[i] ) && guard.bots[i].role == role &&
			( exit < 0 || guard.bots[i].exit == exit ) ) {
			n++;
		}
	}
	return n;
}

// how many leave their posts for where a mate has found them: only good
// players do that much
static int Guard_MaxHelp( bot_state_t *bs, int size ) {
	return bs->settings.skill < 2.5f ? 0 : bs->settings.skill < 4 ? 1 : MAX( 1, size / 2 );
}

static int Guard_TeamSize( void ) {
	int i, n = 0;

	for ( i = 0; i < level.maxclients; i++ ) {
		n += Guard_IsGuard( botstates[i] );
	}
	return n;
}

static float Guard_NearestMate( bot_state_t *bs, const vec3_t p ) {
	float best = 1e9f;
	int i;

	for ( i = 0; i < level.maxclients; i++ ) {
		vec3_t q;
		if ( i == bs->client || !Guard_IsGuard( botstates[i] ) ) {
			continue;
		}
		if ( guard.bots[i].role != GUARD_NONE ) {
			Nav_NodeOrigin( guard.bots[i].node, q );
		} else {
			VectorCopy( botstates[i]->origin, q );
		}
		best = MIN( best, Distance( p, q ) );
	}
	return best;
}

// what to look at from the spot it's at, the most important first
static void Guard_Watch( bot_state_t *bs, const vec3_t first, qboolean out ) {
	guardBot_t *b = &guard.bots[bs->client];
	float sum[GUARD_WATCH] = { 0 };
	int i, j, k;

	b->numWatch = 0;
	b->watching = 0;
	b->watchUntil = FloatTime() + 1.5f + 2 * random();
	if ( first ) {
		VectorCopy( first, b->watch[0] );
		b->watch[0][2] += 16;
		b->numWatch = 1;
	}
	// where the robbers would first come into view on each way
	for ( i = 0; i < guard.numRoutes; i++ ) {
		guardRoute_t *r = &guard.routes[i];
		vec3_t to;
		if ( ( r->exit >= 0 ) != out ) {
			continue;
		}
		for ( j = 0; j < r->num; j++ ) {
			float d;
			VectorCopy( guard.points[r->point[j]], to );
			to[2] += 16;
			d = Distance( bs->eye, to );
			if ( d > 150 && d < 1300 && Guard_Sees( bs->eye, to ) ) {
				break;
			}
		}
		if ( j == r->num ) {
			continue;
		}
		for ( k = 0; k < b->numWatch; k++ ) {
			if ( Distance( b->watch[k], to ) < 200 ) {
				sum[k] += r->weight;
				break;
			}
		}
		if ( k == b->numWatch && k < GUARD_WATCH ) {
			VectorCopy( to, b->watch[k] );
			sum[k] = r->weight;
			b->numWatch++;
		}
	}
	for ( i = first ? 1 : 0; i < b->numWatch; i++ ) {
		for ( j = i + 1; j < b->numWatch; j++ ) {
			if ( sum[j] > sum[i] ) {
				vec3_t t;
				float s = sum[i];
				sum[i] = sum[j];
				sum[j] = s;
				VectorCopy( b->watch[i], t );
				VectorCopy( b->watch[j], b->watch[i] );
				VectorCopy( t, b->watch[j] );
			}
		}
	}
}

static qboolean Guard_LookAt( bot_state_t *bs, const vec3_t at ) {
	vec3_t dir;

	if ( bs->enemy >= 0 ) {
		return qfalse;
	}
	VectorSubtract( at, bs->eye, dir );
	if ( VectorLength( dir ) < 24 ) {
		return qfalse;
	}
	vectoangles( dir, bs->ideal_viewangles );
	return qtrue;
}

/*
A spot within sight of a place, from least to most away from it, that the bot
can be at by then; guard_time has to be for this bot
*/
static int Guard_SpotBy( bot_state_t *bs, const vec3_t at, float least, float most, int by ) {
	static int list[4096];
	vec3_t mins, maxs, p, to;
	int i, n, best = -1;
	float bestScore = 1e9f;

	VectorSet( mins, at[0] - most, at[1] - most, at[2] - 200 );
	VectorSet( maxs, at[0] + most, at[1] + most, at[2] + 250 );
	n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
	if ( !n ) {
		return -1;
	}
	VectorCopy( at, to );
	to[2] += 16;
	for ( i = 0; i < 70; i++ ) {
		int node = list[rand() % n];
		float d, mate, score;

		if ( guard_time[node] > by || Nav_Risky( node ) ) {
			continue;
		}
		Nav_NodeOrigin( node, p );
		d = Distance( p, at );
		if ( d < least || d > most ) {
			continue;
		}
		mate = Guard_NearestMate( bs, p );
		score = guard_time[node] + ( mate < 120 ? 500 : 0 ) + random() * 200;
		if ( score >= bestScore || Nav_Deep( p ) || Nav_HatchAt( p ) != ENTITYNUM_NONE ) {
			continue;
		}
		p[2] += DEFAULT_VIEWHEIGHT;
		if ( !Guard_Sees( p, to ) ) {
			continue;
		}
		bestScore = score;
		best = node;
	}
	return best;
}

/*
How likely a robber that was seen is to be on this way: 1 for no idea
*/
static float Guard_Evidence( bot_state_t *bs, const guardRoute_t *r, int *from ) {
	float f = 1;
	int i, j;

	*from = 0;
	for ( i = 0; i < level.maxclients; i++ ) {
		guardSample_t *s = guard.numSamples[i] ? Guard_Sample( bs, i, 0 ) : NULL;
		float best = 1e9f;
		int at = 0;

		if ( !s || FloatTime() - s->time > 20 || level.clients[i].ps.stats[STAT_HEALTH] <= 0 ) {
			continue;
		}
		for ( j = 0; j < r->num; j++ ) {
			float d = DistanceSquared( s->pos, guard.points[r->point[j]] );
			if ( d < best ) {
				best = d;
				at = j;
			}
		}
		if ( best < Square( 250 ) ) {
			f *= 2.5f;
			// it's further on by now
			*from = MAX( *from, r->time[at] + (int)( ( FloatTime() - s->time ) * 60 ) );
		} else if ( best > Square( 700 ) ) {
			f *= 0.6f;
		}
	}
	return Com_Clamp( 0.1f, 8, f );
}

/*
One of the spots worked out at the start, where this bot adds most to what
the others watch
*/
static qboolean Guard_PickPost( bot_state_t *bs ) {
	guardBot_t *b = &guard.bots[bs->client];
	float worth[GUARD_ROUTES], best = 0, watchOut;
	int from[GUARD_ROUTES], i, j, k, bestSpot = -1;
	float sharp = Guard_Sharp( bs );
	int now = ( level.time - g_roundstarttime - level.roundNoMoveTime ) / 10;

	if ( !Guard_Reach( bs, NAV_FAR ) ) {
		return qfalse;
	}
	// one in a bigger team keeps an eye on the ways out some of the time
	watchOut = Guard_TeamSize() > 3 ? 0.25f : 0.1f;
	for ( i = 0; i < guard.numRoutes; i++ ) {
		guardRoute_t *r = &guard.routes[i];
		worth[i] = r->weight;
		from[i] = 0;
		if ( r->exit >= 0 ) {
			worth[i] *= watchOut;
			from[i] = -99999;
		} else {
			worth[i] *= Guard_Evidence( bs, r, &from[i] );
		}
		// what a mate looks after already
		for ( j = 0; j < level.maxclients; j++ ) {
			guardSpot_t *s;
			int n = 0;
			if ( j == bs->client || !Guard_IsGuard( botstates[j] ) || guard.bots[j].role != GUARD_POST ) {
				continue;
			}
			s = &guard.spots[guard.bots[j].spot];
			for ( k = 0; k < r->num; k++ ) {
				n += ( s->sees[r->point[k] >> 3] >> ( r->point[k] & 7 ) ) & 1;
			}
			if ( n > 3 ) {
				worth[i] *= 0.3f + 0.35f * sharp;
			}
		}
	}
	for ( i = 0; i < guard.numSpots; i++ ) {
		guardSpot_t *s = &guard.spots[i];
		int there = guard_time[s->node];
		float score = 0, mate;
		vec3_t p;

		if ( there >= NAV_FAR ) {
			continue;
		}
		for ( j = 0; j < guard.numRoutes; j++ ) {
			guardRoute_t *r = &guard.routes[j];
			float n = 0;
			for ( k = 0; k < r->num; k++ ) {
				int pt = r->point[k];
				// in time to see them come by
				if ( ( ( s->sees[pt >> 3] >> ( pt & 7 ) ) & 1 ) &&
					( r->exit >= 0 || r->time[k] > MAX( from[j], from[j] ? 0 : MIN( now, 0 ) ) + there + 200 ) ) {
					// by the bank rather than half way there, where they
					// might still go another way
					n += r->exit >= 0 ? 1 : 0.5f + (float)k / r->num;
				}
			}
			score += worth[j] * MIN( n, 7 ) / 7.0f;
		}
		if ( score <= 0 ) {
			continue;
		}
		Nav_NodeOrigin( s->node, p );
		mate = Guard_NearestMate( bs, p );
		score *= ( 1.3f - 0.6f * s->open ) * ( 0.1f + 0.45f * sharp + ( 0.9f - 0.45f * sharp ) * random() );
		// good ones stay close enough to back each other up
		score *= mate < 110 ? 0.2f : mate < 900 ? 0.7f + 0.6f * sharp : 1;
		// it takes something to give up a good spot
		if ( b->role == GUARD_POST && b->spot == i ) {
			score *= 1.3f;
		}
		if ( score > best ) {
			best = score;
			bestSpot = i;
		}
	}
	if ( bestSpot < 0 ) {
		return qfalse;
	}
	b->spot = bestSpot;
	b->exit = -1;
	Nav_NodeOrigin( guard.spots[bestSpot].node, b->about );
	Guard_GoTo( bs, GUARD_POST, guard.spots[bestSpot].node, b->about );
	b->repost = FloatTime() + 25 + 30 * random();
	return qtrue;
}

/*
The gold is on its way out, last known to be at node age hundredths of a
second ago: get to where it'll come by, before it does
*/
static qboolean Guard_CutOff( bot_state_t *bs, const guardNews_t *news, int age ) {
	guardBot_t *b = &guard.bots[bs->client];
	float best = 0, least = NAV_FAR;
	int e, k, bestExit = -1, bestNode = -1, slowest = 0;
	guardSample_t *before = news->client >= 0 ? Guard_Sample( bs, news->client, 3 ) : NULL;
	vec3_t about;

	for ( e = 0; e < guard.numExits; e++ ) {
		int t = guard.toExit[e][news->node];
		if ( t < NAV_FAR ) {
			least = MIN( least, t );
			slowest = MAX( slowest, t );
		}
	}
	if ( least >= NAV_FAR || !Guard_Reach( bs, MAX( slowest + 300, 1500 ) ) ) {
		return qfalse;
	}
	for ( e = 0; e < guard.numExits; e++ ) {
		const unsigned short *time = guard.toExit[e];
		int node = news->node, total = time[node], meet = -1, t = 0;
		float worth;

		if ( total >= NAV_FAR ) {
			continue;
		}
		worth = exp( -( total - least ) / ( 0.3f * least + 200 ) );
		// has it been getting nearer to this one?
		if ( before && before->node >= 0 && time[before->node] < NAV_FAR && news->time - before->time > 0.4f ) {
			float gain = ( time[before->node] - total ) / ( ( news->time - before->time ) * 100 );
			worth *= exp( 1.5f * Com_Clamp( -1, 1, gain ) );
		}
		for ( k = 0; k < guard.numRoutes; k++ ) {
			// where they like to go
			if ( guard.routes[k].exit == e && guard.routes[k].vault == news->vault && guard.routes[k].usual > 0 ) {
				worth *= MIN( guard.routes[k].weight / guard.routes[k].usual, 3 );
				break;
			}
		}
		// the first place on its way this bot can be at first
		for ( k = 0; k < 4000; k++ ) {
			const navEdge_t *edge;
			if ( guard_time[node] + 60 < t - age ) {
				meet = node;
				break;
			}
			edge = Nav_Next( time, node, GUARD_BREACH );
			if ( !edge ) {
				break;
			}
			node = edge->to;
			t = total - time[node];
		}
		if ( meet < 0 ) {
			// it may have been held up
			meet = node;
			worth *= guard_time[node] < NAV_FAR ? 0.3f : 0;
		} else {
			worth *= 1.5f - 0.5f * t / ( total + 1 );
		}
		worth *= pow( 0.35f, Guard_Count( bs, GUARD_CUTOFF, e ) );
		if ( b->role == GUARD_CUTOFF && b->exit == e ) {
			worth *= 1.5f;
		}
		worth *= 0.8f + 0.4f * random();
		if ( worth > best ) {
			best = worth;
			bestExit = e;
			bestNode = meet;
		}
	}
	if ( bestExit < 0 ) {
		return qfalse;
	}
	Nav_NodeOrigin( bestNode, about );
	// still good?
	if ( b->role == GUARD_CUTOFF && b->exit == bestExit && Distance( about, b->about ) < 250 && guard_time[b->node] < NAV_FAR ) {
		return qtrue;
	}
	k = Guard_SpotBy( bs, about, 60, 350, guard_time[bestNode] + 120 );
	b->exit = bestExit;
	Guard_GoTo( bs, GUARD_CUTOFF, k >= 0 ? k : bestNode, about );
	return qtrue;
}

// the freshest trace of a robber somebody told of, or this bot has itself
static guardSample_t *Guard_Trace( bot_state_t *bs, qboolean own, float since ) {
	guardSample_t *best = NULL;
	int i, j;

	for ( i = 0; i < level.maxclients; i++ ) {
		if ( !guard.numSamples[i] || level.clients[i].ps.stats[STAT_HEALTH] <= 0 ) {
			continue;
		}
		for ( j = 0; j < GUARD_SAMPLES; j++ ) {
			guardSample_t *s = Guard_Sample( bs, i, j );
			if ( !s ) {
				break;
			}
			if ( ( s->by == bs->client ) == own && FloatTime() - s->time < since && s->node >= 0 &&
				( !best || s->time > best->time ) ) {
				best = s;
				break;
			}
		}
	}
	return best;
}

static void Guard_Decide( bot_state_t *bs ) {
	guardBot_t *b = &guard.bots[bs->client];
	guardNews_t *news = Guard_GoldNews( bs );
	guardSample_t *s;
	int node;

	if ( news && news->time > b->newsTime + 0.1f && ( news->state != GOLD_TAKEN || b->role != GUARD_CUTOFF ) ) {
		b->decide = 0;
	}
	// one at a time, so that they don't hold up the game
	if ( b->decide > FloatTime() || guard.thought == level.time || Nav_Busy() ) {
		return;
	}
	guard.thought = level.time;
	b->decide = FloatTime() + ( b->role == GUARD_CUTOFF ? 1.5f : 1 ) + 0.5f * random();
	if ( news ) {
		float age = FloatTime() - news->time;
		qboolean vault = Distance( news->pos, guard.vaultPos[news->vault] ) < 64;

		b->newsTime = news->time;
		if ( news->state == GOLD_LOOSE && vault && age > 8 && !Guard_InView( bs, news->pos, 2000 ) &&
			!Guard_Count( bs, GUARD_GOLD, -1 ) ) {
			// nobody's there to see it: it'll have been taken
			if ( Guard_CutOff( bs, news, ( age - 5 ) * 100 ) ) {
				return;
			}
		} else if ( news->state == GOLD_LOOSE ) {
			int size = Guard_TeamSize(), want = vault ? ( size + 1 ) / 2 : ( size * 2 + 2 ) / 3;
			if ( b->role == GUARD_GOLD && Distance( b->about, news->pos ) < 64 ) {
				return;
			}
			if ( Guard_Count( bs, GUARD_GOLD, -1 ) < want && Guard_Reach( bs, NAV_FAR ) ) {
				node = Guard_SpotBy( bs, news->pos, 100, 600, NAV_FAR - 1 );
				if ( node < 0 && guard_time[news->node] < NAV_FAR ) {
					node = news->node;
				}
				if ( node >= 0 ) {
					Guard_GoTo( bs, GUARD_GOLD, node, news->pos );
					return;
				}
			}
			if ( Guard_CutOff( bs, news, -300 ) ) {
				return;
			}
		} else if ( Guard_CutOff( bs, news, age * 100 ) ) {
			return;
		}
	}
	// it just lost sight of one, or heard something
	s = Guard_Trace( bs, qtrue, 6 );
	if ( s ) {
		if ( !b->goAfterSet ) {
			b->goAfterSet = qtrue;
			b->goAfter = random() < 0.4f;
		}
		if ( b->goAfter && ( b->role != GUARD_LOOK || Distance( b->about, s->pos ) > 150 ) &&
			Distance( bs->origin, s->pos ) < 900 && Guard_Reach( bs, 800 ) &&
			( node = Guard_SpotBy( bs, s->pos, 0, 300, 799 ) ) >= 0 ) {
			Guard_GoTo( bs, GUARD_LOOK, node, s->pos );
			return;
		}
		if ( b->role != GUARD_NONE ) {
			return;
		}
	} else {
		b->goAfterSet = qfalse;
	}
	// a mate has found them
	s = Guard_Trace( bs, qfalse, 6 );
	if ( s ) {
		if ( b->role == GUARD_HELP && Distance( b->about, s->pos ) < 300 ) {
			return;
		}
		if ( Guard_Count( bs, GUARD_HELP, -1 ) < Guard_MaxHelp( bs, Guard_TeamSize() ) && Guard_Reach( bs, 1000 ) &&
			( node = Guard_SpotBy( bs, s->pos, 150, 700, 999 ) ) >= 0 ) {
			Guard_GoTo( bs, GUARD_HELP, node, s->pos );
			return;
		}
	}
	// the others think again about where they'll come
	if ( b->role == GUARD_POST && !( s && s->time > b->newsTime + 8 ) && b->repost > FloatTime() ) {
		return;
	}
	if ( s ) {
		b->newsTime = s->time;
	}
	if ( ( b->role == GUARD_LOOK || b->role == GUARD_HELP ) && FloatTime() - b->onTime < 4 ) {
		return;
	}
	Guard_PickPost( bs );
}

static void Guard_Stand( bot_state_t *bs ) {
	guardBot_t *b = &guard.bots[bs->client];
	guardSample_t *s;

	Rob_Wait( bs );
	if ( !b->there ) {
		b->there = qtrue;
		b->posted = qtrue;
		Guard_Watch( bs, b->role == GUARD_POST ? NULL : b->about, b->role == GUARD_CUTOFF );
	}
	// where one of them was a moment ago, or a noise came from
	s = Guard_Trace( bs, qtrue, 3 );
	if ( s ) {
		vec3_t at;
		VectorCopy( s->pos, at );
		at[2] += 16;
		if ( Guard_LookAt( bs, at ) ) {
			return;
		}
	}
	if ( !b->numWatch ) {
		return;
	}
	if ( b->watchUntil < FloatTime() ) {
		// mostly where it matters most
		b->watching = random() < 0.5f ? 0 : rand() % b->numWatch;
		b->watchUntil = FloatTime() + 1.2f + 2.5f * random();
	}
	Guard_LookAt( bs, b->watch[b->watching] );
}

/*
It runs to its first post and to where it's needed, but walks up to robbers it
hasn't been spotted by, and to another post later on. Nobody has time for that
with the gold on its way out.
*/
static qboolean Guard_ShouldSneak( bot_state_t *bs ) {
	guardBot_t *b = &guard.bots[bs->client];
	guardSample_t *s;

	if ( Guard_GoldNews( bs ) ) {
		return qfalse;
	}
	s = Guard_Trace( bs, qtrue, 8 );
	if ( !s ) {
		s = Guard_Trace( bs, qfalse, 8 );
	}
	if ( s ) {
		return Distance( s->pos, bs->origin ) < GUARD_EARSHOT;
	}
	return b->role == GUARD_POST && b->posted;
}

/*
Called after the AI nodes ran, for everything a defender does apart from
fighting
*/
void Guard_Actions( bot_state_t *bs ) {
	guardBot_t *b = &guard.bots[bs->client];

	Guard_Update();
	if ( !Rob_Begin( bs ) ) {
		return;
	}
	Guard_Sense( bs );
	BotBR_PutAwayDynamite( bs );
	Rob_Quiet( bs, Guard_ShouldSneak( bs ) );
	if ( Rob_GuardBusy( bs ) ) {
		b->onTime = FloatTime();
		b->pathTime = 0;	// that was another way
		return;
	}
	if ( bs->enemy >= 0 && bs->ainode == AINode_Battle_Fight ) {
		Rob_Fighting( bs );
		b->onTime = FloatTime();
		b->pathTime = 0;
		b->there = qfalse;
		return;
	}
	if ( BotIsBuying( bs ) ) {
		Rob_Wait( bs );
		b->onTime = FloatTime();
		b->pathTime = 0;
		return;
	}
	Guard_Decide( bs );
	if ( bot_br_debug.integer && b->saidDebug < FloatTime() ) {
		b->saidDebug = FloatTime() + 1;
		G_Printf( "GUARDAT %d t=%.0f (%.0f %.0f %.0f) %s%s to (%.0f %.0f %.0f) about (%.0f %.0f %.0f) exit %d enemy %d\n", bs->client,
			FloatTime(), bs->origin[0], bs->origin[1], bs->origin[2], guard_roles[b->role], b->there ? " there" : "", bs->br_goal[0],
			bs->br_goal[1], bs->br_goal[2], b->about[0], b->about[1], b->about[2], b->exit, bs->enemy );
	}
	if ( b->role == GUARD_NONE || b->there ) {
		Guard_Stand( bs );
		return;
	}
	if ( Distance( bs->origin, b->onPos ) > 60 ) {
		VectorCopy( bs->origin, b->onPos );
		b->onTime = FloatTime();
	}
	if ( b->pathTime <= 0 && !Nav_Busy() ) {
		b->pathTime = FloatTime() + 1;
		// mostly it isn't far, and that's quicker to work out
		if ( Guard_Reach( bs, 1000 ) && ( guard_time[b->node] < NAV_FAR || Guard_Reach( bs, NAV_FAR ) ) ) {
			Rob_SetPath( bs, guard_time, b->node );
		}
	}
	if ( Rob_GuardWalk( bs ) ) {
		if ( FloatTime() - b->onTime > 6 ) {
			// not getting there
			b->role = GUARD_NONE;
			b->decide = 0;
		}
		return;
	}
	if ( Rob_Node( bs ) == b->node || Distance( bs->origin, bs->br_goal ) < 40 ) {
		b->onTime = FloatTime();
		Guard_Stand( bs );
		return;
	}
	// lost the way, or that was the first part of a long one
	if ( b->pathTime < FloatTime() ) {
		b->pathTime = 0;
	}
	if ( FloatTime() - b->onTime > 3 ) {
		b->role = GUARD_NONE;
		b->decide = 0;
		b->onTime = FloatTime();
	}
	Rob_Wait( bs );
}

// does it know the gold is out, and so that there's no point in waiting?
qboolean Guard_KnowsGoldIsOut( bot_state_t *bs ) {
	return Guard_GoldNews( bs ) != NULL;
}
