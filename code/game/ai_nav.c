/*
===========================================================================
A walk over the whole map

The bot library's own map (the AAS) leaves out a lot of what Bank Robbery
needs: vaults behind doors only dynamite opens, pits and cellars with a
ladder out, escapes past a ledge, anything fenced off for the bots of old.
So at the start of a level this walks the map the way a player would, from
every spawn point and item, in steps of NAV_GRID: up steps, jumping up
ledges, dropping off them and up and down ladders, without going through
anything solid. What it finds is a graph of nodes, spots a player can
stand, and edges, the steps between them.

Doors and breakables come and go during a round. The walk is done with
them in place and again without, and an edge that is only there in one of
the two remembers the entity it depends on.

The graph doesn't know about bots or robberies; ai_rob.c does.

Released under the GNU General Public License, version 2 or later.
===========================================================================
*/

#include "g_local.h"
#include "../botlib/botlib.h"
#include "../botlib/be_aas.h"
#include "ai_nav.h"

#define NAV_GRID		16
#define NAV_MAX_EDGES	1400000
#define NAV_HASH		65536
#define NAV_STEP		22.0f		// as bg_pmove
#define NAV_LEDGE		40.0f		// what a jump gets up
#define NAV_LEDGE_MAX	58.0f		// with a step at the top of it
#define NAV_MAX_DROP	160.0f		// falls that don't hurt
#define NAV_COST_LUCK	3000	// hundredths of a second, for a way that often kills
#define NAV_MAX_FALL	260.0f		// that don't kill
#define NAV_MAX_CLIMB	640.0f
#define NAV_SPEED		200.0f
#define NAV_LADDER_SPEED 150.0f
#define NAV_MASK		( ( MASK_PLAYERSOLID & ~( CONTENTS_BOTCLIP | CONTENTS_BODY ) ) | CONTENTS_MOVER )

static const vec3_t	nav_mins = { -15, -15, -24 }, nav_maxs = { 15, 15, 32 };
static const int	nav_dirs[4][2] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };

typedef struct {
	short	origin[3];
	short	cell[2];
	int		next;			// in its hash chain
	int		firstEdge;
	byte	numEdges;
	byte	risky;			// right by a drop: 1 a deep one, 2 one that kills
} navNode_t;

// an edge as seen from where it leads to, in one piece as searching is mostly
// waiting for memory
typedef struct {
	int				from;
	unsigned short	cost;
	byte			ent;
	byte			needs;
} navIn_t;

static struct {
	qboolean	valid;
	int			levelStart;
	int			numNodes, numEdges;
	navNode_t	nodes[NAV_MAX_NODES];
	navEdge_t	edges[NAV_MAX_EDGES];
	int			hash[NAV_HASH];
	// edges by the node they lead to
	int			firstIn[NAV_MAX_NODES + 1];
	navIn_t		in[NAV_MAX_EDGES];
	int			numEnts;
	int			ents[NAV_MAX_ENTS];		// doors and breakables
	qboolean	overflow;
} nav;

/*
==================
Building
==================
*/

static struct { vec3_t mins, maxs; } nav_hurt[64];
static int nav_numHurt;

static void Nav_Trace( trace_t *tr, const vec3_t a, const vec3_t b ) {
	trap_Trace( tr, a, nav_mins, nav_maxs, b, ENTITYNUM_NONE, NAV_MASK );
}

static int Nav_Cell( float v ) {
	return (int)floor( v / NAV_GRID + 0.5f );
}

static int Nav_HashKey( int cx, int cy ) {
	return ( ( cx * 73856093 ) ^ ( cy * 19349663 ) ) & ( NAV_HASH - 1 );
}

qboolean Nav_Hurts( const vec3_t p ) {
	int i;

	for ( i = 0; i < nav_numHurt; i++ ) {
		if ( p[0] + 15 > nav_hurt[i].mins[0] && p[0] - 15 < nav_hurt[i].maxs[0] &&
			p[1] + 15 > nav_hurt[i].mins[1] && p[1] - 15 < nav_hurt[i].maxs[1] &&
			p[2] + 32 > nav_hurt[i].mins[2] && p[2] - 24 < nav_hurt[i].maxs[2] ) {
			return qtrue;
		}
	}
	return qfalse;
}

static int Nav_FindNode( int cx, int cy, const vec3_t p, float slack ) {
	int i;

	for ( i = nav.hash[Nav_HashKey( cx, cy )]; i >= 0; i = nav.nodes[i].next ) {
		navNode_t *n = &nav.nodes[i];
		if ( n->cell[0] == cx && n->cell[1] == cy && fabs( n->origin[0] - p[0] ) <= slack &&
			fabs( n->origin[1] - p[1] ) <= slack && fabs( n->origin[2] - p[2] ) <= 4 ) {
			return i;
		}
	}
	return -1;
}

static int Nav_AddNode( const vec3_t p ) {
	int cx = Nav_Cell( p[0] ), cy = Nav_Cell( p[1] ), key, i;
	navNode_t *n;

	i = Nav_FindNode( cx, cy, p, 1 );
	if ( i >= 0 ) {
		return i;
	}
	if ( nav.numNodes == NAV_MAX_NODES ) {
		nav.overflow = qtrue;
		return -1;
	}
	n = &nav.nodes[nav.numNodes];
	n->origin[0] = (int)floor( p[0] + 0.5f );
	n->origin[1] = (int)floor( p[1] + 0.5f );
	n->origin[2] = (int)ceil( p[2] );
	n->cell[0] = cx;
	n->cell[1] = cy;
	n->numEdges = 0;
	n->risky = 0;
	key = Nav_HashKey( cx, cy );
	n->next = nav.hash[key];
	nav.hash[key] = nav.numNodes;
	return nav.numNodes++;
}

typedef struct {
	vec3_t	end;
	int		type, dir, cost;
	float	height;			// it was done at, above the start
	int		ground;			// entity it ends on
	int		side;
} navStep_t;

qboolean Nav_Deep( const vec3_t p ) {
	vec3_t at;

	VectorCopy( p, at );
	at[2] += 20;
	return ( trap_PointContents( at, ENTITYNUM_NONE ) & ( CONTENTS_LAVA | CONTENTS_SLIME | CONTENTS_WATER ) ) != 0;
}

// down onto the floor from p
static qboolean Nav_Land( const vec3_t p, float from, navStep_t *step ) {
	vec3_t down;
	trace_t tr;
	float drop;

	VectorSet( down, p[0], p[1], from - NAV_MAX_FALL );
	Nav_Trace( &tr, p, down );
	if ( tr.startsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < 0.7f ) {
		return qfalse;
	}
	VectorCopy( tr.endpos, step->end );
	step->ground = tr.entityNum;
	drop = from - step->end[2];
	step->type = drop > NAV_STEP ? NAV_DROP : drop < -NAV_STEP ? NAV_JUMP : NAV_WALK;
	step->cost = 0;
	if ( drop > NAV_STEP ) {
		step->cost = (int)( sqrt( 2 * drop / 900.0f ) * 100 );
		if ( drop > NAV_MAX_DROP ) {
			step->cost += 800 + (int)( drop - NAV_MAX_DROP ) * 20;
		}
	}
	if ( Nav_Hurts( step->end ) ) {
		return qfalse;
	}
	return !Nav_Deep( step->end );
}

/*
From a to the floor at (x, y), a grid step away, by walking, jumping up or
dropping down. side: the spot is off to the side of the way there, which a
player would slide to first.
*/
static qboolean Nav_TryStep( const vec3_t a, float x, float y, int side, navStep_t *step ) {
	static const float raise[] = { 0, 9, 16, NAV_STEP, NAV_LEDGE, NAV_LEDGE_MAX };
	float last = -2;
	int r;

	for ( r = 0; r < ARRAY_LEN( raise ); r++ ) {
		vec3_t up, ahead;
		trace_t tr;

		VectorCopy( a, up );
		up[2] += raise[r];
		// level first: a lintel may leave no room to step up under it
		if ( r ) {
			Nav_Trace( &tr, a, up );
			if ( tr.startsolid || tr.endpos[2] - a[2] <= last + 1 ) {
				return qfalse;		// no more head room than before
			}
			VectorCopy( tr.endpos, up );
		}
		last = up[2] - a[2];
		if ( side ) {
			VectorSet( ahead, side == 1 ? a[0] : x, side == 1 ? y : a[1], up[2] );
			Nav_Trace( &tr, up, ahead );
			if ( tr.fraction < 1.0f ) {
				continue;
			}
			VectorCopy( ahead, up );
		}
		VectorSet( ahead, x, y, up[2] );
		Nav_Trace( &tr, up, ahead );
		if ( tr.fraction < 1.0f ) {
			continue;
		}
		if ( !Nav_Land( ahead, a[2], step ) ) {
			return qfalse;
		}
		step->height = r ? last : 0;
		step->side = side;
		if ( step->type == NAV_WALK && raise[r] > NAV_STEP ) {
			step->type = NAV_JUMP;		// over something
		}
		step->cost += (int)( sqrt( Square( x - a[0] ) + Square( y - a[1] ) ) * 100 / NAV_SPEED + 0.5f );
		if ( step->type == NAV_JUMP ) {
			step->cost += 50;
		} else if ( step->type == NAV_WALK && step->end[2] > a[2] + 4 ) {
			// a ditch on the way, which a player would get stuck in?
			vec3_t low;
			VectorSet( ahead, ( x + a[0] ) * 0.5f, ( y + a[1] ) * 0.5f, up[2] );
			VectorCopy( ahead, low );
			low[2] = a[2] - 24;
			Nav_Trace( &tr, ahead, low );
			if ( tr.endpos[2] < a[2] - 4 ) {
				step->cost += 200;
			}
		}
		return qtrue;
	}
	return qfalse;
}

static qboolean Nav_LadderAt( const vec3_t p, int d ) {
	vec3_t ahead;
	trace_t tr;

	VectorSet( ahead, p[0] + nav_dirs[d][0] * 20, p[1] + nav_dirs[d][1] * 20, p[2] );
	trap_Trace_New( &tr, p, nav_mins, nav_maxs, ahead, ENTITYNUM_NONE, NAV_MASK );
	return tr.fraction < 1.0f && !tr.startsolid && ( tr.surfaceFlags & SURF_LADDER );
}

#define NAV_MAX_STEPS	48

typedef struct {
	int			node;
	int			down;		// the same way back is a climb down
	navStep_t	s;
} navFound_t;

/*
Up the ladder that's d of a: everywhere it's possible to get off it
*/
static int Nav_Climb( const vec3_t a, int d, navFound_t *found, int max ) {
	vec3_t top, p;
	trace_t tr;
	float h, last = 0;
	int n = 0, i;

	// one that leans or starts above the floor takes a jump to catch
	for ( h = 0; h <= NAV_LEDGE; h += 8 ) {
		VectorSet( p, a[0], a[1], a[2] + h );
		if ( Nav_LadderAt( p, d ) ) {
			break;
		}
	}
	if ( h > NAV_LEDGE ) {
		return 0;
	}
	last = h;
	VectorCopy( a, top );
	top[2] += NAV_MAX_CLIMB;
	Nav_Trace( &tr, a, top );
	for ( h = 8; h <= tr.endpos[2] - a[2]; h += 8 ) {
		VectorSet( p, a[0], a[1], a[2] + h );
		if ( Nav_LadderAt( p, d ) ) {
			last = h;
		} else if ( h > last + NAV_STEP ) {
			break;
		}
		if ( h < NAV_LEDGE ) {
			continue;
		}
		for ( i = 0; i < 4 && n < max; i++ ) {
			vec3_t ahead;
			trace_t t2;
			navStep_t *s = &found[n].s;
			int j;

			VectorSet( ahead, p[0] + nav_dirs[i][0] * NAV_GRID, p[1] + nav_dirs[i][1] * NAV_GRID, p[2] );
			Nav_Trace( &t2, p, ahead );
			if ( t2.fraction < 1.0f || !Nav_Land( ahead, p[2], s ) || p[2] - s->end[2] > NAV_STEP ) {
				continue;
			}
			for ( j = 0; j < n; j++ ) {
				if ( Distance( found[j].s.end, s->end ) < 8 ) {
					break;
				}
			}
			if ( j < n ) {
				continue;
			}
			s->type = NAV_CLIMB;
			s->dir = d;
			s->height = h;
			s->side = 0;
			// off to the side a player can hold on till over the floor; off
			// backwards it may well fall back down
			s->cost = (int)( h * 100 / NAV_LADDER_SPEED ) + ( i == d ? 30 : i == ( d ^ 2 ) ? 400 : 50 );
			found[n].down = qtrue;
			n++;
		}
	}
	return n;
}

// everywhere a player at a can step to
static int Nav_Explore( const vec3_t a, navFound_t *found ) {
	int cx = Nav_Cell( a[0] ), cy = Nav_Cell( a[1] ), dx, dy, n = 0, i;
	qboolean open[4] = { qfalse, qfalse, qfalse, qfalse };

	for ( dy = -1; dy <= 1; dy++ ) {
		for ( dx = -1; dx <= 1; dx++ ) {
			static const int nudge[] = { 4, -4, 8, -8 };
			float x = ( cx + dx ) * NAV_GRID, y = ( cy + dy ) * NAV_GRID;
			navStep_t *s = &found[n].s;

			if ( !dx && !dy ) {
				continue;
			}
			found[n].down = qfalse;
			s->dir = 0;
			if ( Nav_TryStep( a, x, y, 0, s ) ) {
				for ( i = 0; i < 4; i++ ) {
					if ( nav_dirs[i][0] == dx && nav_dirs[i][1] == dy ) {
						open[i] = qtrue;
					}
				}
				n++;
				continue;
			}
			if ( dx && dy ) {
				continue;
			}
			// a narrow way that doesn't line up with the grid
			for ( i = 0; i < ARRAY_LEN( nudge ); i++ ) {
				if ( Nav_TryStep( a, dx ? x : x + nudge[i], dx ? y + nudge[i] : y, dx ? 1 : 2, s ) ) {
					n++;
					break;
				}
			}
		}
	}
	for ( i = 0; i < 4; i++ ) {
		if ( !open[i] && n < NAV_MAX_STEPS ) {
			n += Nav_Climb( a, i, found + n, NAV_MAX_STEPS - n );
		}
	}
	return n;
}

static void Nav_Seed( const vec3_t origin ) {
	vec3_t p, down;
	trace_t tr;
	navStep_t s;
	int i;
	static const int off[][2] = { { 0, 0 }, { 8, 0 }, { -8, 0 }, { 0, 8 }, { 0, -8 }, { 16, 0 }, { -16, 0 }, { 0, 16 }, { 0, -16 } };

	for ( i = 0; i < ARRAY_LEN( off ); i++ ) {
		VectorSet( p, Nav_Cell( origin[0] ) * NAV_GRID + off[i][0], Nav_Cell( origin[1] ) * NAV_GRID + off[i][1],
			origin[2] + 9 );
		VectorCopy( p, down );
		down[2] -= 128;
		Nav_Trace( &tr, p, down );
		if ( tr.startsolid || tr.fraction >= 1.0f ) {
			continue;
		}
		if ( Nav_Land( p, tr.endpos[2], &s ) ) {
			Nav_AddNode( s.end );
			return;
		}
	}
}

static qboolean Nav_IsDoor( const gentity_t *ent ) {
	return !Q_stricmp( ent->classname, "func_door" ) || !Q_stricmp( ent->classname, "func_door_rotating" );
}

static qboolean Nav_IsBreakable( const gentity_t *ent ) {
	return !Q_stricmp( ent->classname, "func_breakable" );
}

// things that move on their own can't be counted on, nor walked around
static qboolean Nav_Moves( const gentity_t *ent ) {
	return !Q_stricmp( ent->classname, "func_train" ) || !Q_stricmp( ent->classname, "func_rotating" ) ||
		!Q_stricmp( ent->classname, "func_pendulum" ) || !Q_stricmp( ent->classname, "func_bobbing" ) ||
		!Q_stricmp( ent->classname, "func_plat" );
}

static int Nav_EntIndex( int entnum ) {
	int i;

	for ( i = 0; i < nav.numEnts; i++ ) {
		if ( nav.ents[i] == entnum ) {
			return i + 1;
		}
	}
	return 0;
}

// the door or breakable in the way of a step, with them all in place
static int Nav_Blocker( const vec3_t a, const navStep_t *s ) {
	vec3_t at[5];
	trace_t tr;
	int i, n = 0, e;

	VectorCopy( a, at[n] );
	n++;
	VectorSet( at[n], a[0], a[1], a[2] + s->height );
	n++;
	if ( s->side ) {
		VectorSet( at[n], s->side == 1 ? a[0] : s->end[0], s->side == 1 ? s->end[1] : a[1], a[2] + s->height );
		n++;
	}
	VectorSet( at[n], s->end[0], s->end[1], a[2] + s->height );
	n++;
	VectorCopy( s->end, at[n] );
	n++;
	for ( i = 0; i < n - 1; i++ ) {
		Nav_Trace( &tr, at[i], at[i + 1] );
		if ( tr.fraction < 1.0f || tr.startsolid ) {
			e = Nav_EntIndex( tr.entityNum );
			if ( e ) {
				return e;
			}
		}
	}
	// it was the floor there, or the floor is in the way from below
	Nav_Trace( &tr, a, s->end );
	return tr.fraction < 1.0f || tr.startsolid ? Nav_EntIndex( tr.entityNum ) : 0;
}

static int nav_numMovers, nav_movers[256];
static vec3_t nav_entMins[NAV_MAX_ENTS], nav_entMaxs[NAV_MAX_ENTS];

static void Nav_LinkEnts( qboolean link ) {
	int i;

	for ( i = 0; i < nav.numEnts; i++ ) {
		if ( link ) {
			trap_LinkEntity( &g_entities[nav.ents[i]] );
		} else {
			trap_UnlinkEntity( &g_entities[nav.ents[i]] );
		}
	}
}

static qboolean Nav_NearEnt( const vec3_t p ) {
	int i;

	for ( i = 0; i < nav.numEnts; i++ ) {
		if ( p[0] + 34 > nav_entMins[i][0] && p[0] - 34 < nav_entMaxs[i][0] &&
			p[1] + 34 > nav_entMins[i][1] && p[1] - 34 < nav_entMaxs[i][1] &&
			p[2] + 92 > nav_entMins[i][2] && p[2] - NAV_MAX_FALL - 24 < nav_entMaxs[i][2] ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void Nav_AddEdge( int from, int to, int type, int dir, int cost, int ent, int needs ) {
	navNode_t *n = &nav.nodes[from];
	navEdge_t *e;

	if ( nav.numEdges == NAV_MAX_EDGES || n->numEdges == 255 ) {
		nav.overflow = qtrue;
		return;
	}
	e = &nav.edges[nav.numEdges++];
	e->to = to;
	e->type = type;
	e->dir = dir;
	e->cost = MIN( cost, 3000 );
	e->ent = ent;
	e->needs = needs;
	n->numEdges++;
}

/*
All steps from one node, with the doors and breakables in place and
without them. qfalse when out of room.
*/
static struct { int from, to, cost; byte dir, ent; } nav_down[2048];
static int nav_numDown;

static void Nav_Expand( int node ) {
	navFound_t with[NAV_MAX_STEPS], without[NAV_MAX_STEPS];
	vec3_t a;
	int nw, no, i, j;
	trace_t tr;
	qboolean nearEnt;

	VectorSet( a, nav.nodes[node].origin[0], nav.nodes[node].origin[1], nav.nodes[node].origin[2] );
	nav.nodes[node].firstEdge = nav.numEdges;
	nearEnt = Nav_NearEnt( a );

	// without them, a node may be in mid air or, with them, in a wall
	if ( nearEnt ) {
		vec3_t below;
		VectorCopy( a, below );
		below[2] -= 4;
		Nav_LinkEnts( qfalse );
		Nav_Trace( &tr, a, below );
		no = tr.startsolid || tr.fraction >= 1.0f ? -1 : Nav_Explore( a, without );
		Nav_LinkEnts( qtrue );
		Nav_Trace( &tr, a, below );
		nw = tr.startsolid || tr.fraction >= 1.0f ? -1 : Nav_Explore( a, with );
	} else {
		nw = Nav_Explore( a, with );
		no = 0;
	}

	for ( i = 0; i < no; i++ ) {
		without[i].node = 0;
	}
	for ( i = 0; i < nw; i++ ) {
		int ent = 0, to = Nav_AddNode( with[i].s.end );
		if ( to < 0 ) {
			return;
		}
		with[i].node = to;
		if ( nearEnt ) {
			vec3_t at;
			// rounded into the slope of a lid, it would count as inside
			Nav_NodeOrigin( to, at );
			Nav_Trace( &tr, at, at );
			if ( tr.startsolid ) {
				continue;
			}
			for ( j = 0; j < no; j++ ) {
				if ( Distance( without[j].s.end, with[i].s.end ) < 4 && without[j].s.type == with[i].s.type ) {
					break;
				}
			}
			if ( j < no ) {
				without[j].node = -1;		// there either way
			} else {
				// gone with the entity it stands on, here or there
				ent = Nav_EntIndex( with[i].s.ground );
				if ( !ent ) {
					vec3_t below;
					VectorCopy( a, below );
					below[2] -= 4;
					Nav_Trace( &tr, a, below );
					ent = tr.fraction < 1.0f ? Nav_EntIndex( tr.entityNum ) : 0;
				}
			}
		}
		Nav_AddEdge( node, to, with[i].s.type, with[i].s.dir, with[i].s.cost, ent, ent != 0 );
		if ( with[i].down && nav_numDown < ARRAY_LEN( nav_down ) ) {
			nav_down[nav_numDown].from = to;
			nav_down[nav_numDown].to = node;
			nav_down[nav_numDown].cost = with[i].s.cost;
			nav_down[nav_numDown].dir = with[i].s.dir;
			nav_down[nav_numDown++].ent = 0;
		}
	}
	for ( i = 0; i < no; i++ ) {
		int ent, to;
		if ( without[i].node == -1 ) {
			continue;
		}
		to = Nav_AddNode( without[i].s.end );
		if ( to < 0 ) {
			return;
		}
		ent = Nav_Blocker( a, &without[i].s );
		if ( !ent && nw < 0 ) {
			// the node itself is where the entity is
			trap_Trace( &tr, a, nav_mins, nav_maxs, a, ENTITYNUM_NONE, NAV_MASK );
			ent = Nav_EntIndex( tr.entityNum );
			if ( !ent ) {
				continue;
			}
		}
		// from a node inside the door the way through has been paid for
		Nav_AddEdge( node, to, without[i].s.type, without[i].s.dir, without[i].s.cost, nw < 0 ? 0 : ent, 0 );
		if ( without[i].down && nav_numDown < ARRAY_LEN( nav_down ) ) {
			nav_down[nav_numDown].from = to;
			nav_down[nav_numDown].to = node;
			nav_down[nav_numDown].cost = without[i].s.cost;
			nav_down[nav_numDown].dir = without[i].s.dir;
			nav_down[nav_numDown++].ent = ent;
		}
	}
}

// the climbs down, known only once the ladder has been found from below
static void Nav_AddDescents( void ) {
	int i, j;

	for ( i = 0; i < nav_numDown; i++ ) {
		navNode_t *n = &nav.nodes[nav_down[i].from];
		int first = nav.numEdges;

		if ( nav.numEdges + n->numEdges + 1 >= NAV_MAX_EDGES || n->numEdges == 255 ) {
			return;
		}
		// room for one more: move its edges to the end
		for ( j = 0; j < n->numEdges; j++ ) {
			nav.edges[nav.numEdges++] = nav.edges[n->firstEdge + j];
			nav.edges[n->firstEdge + j].cost = NAV_FAR;
		}
		n->firstEdge = first;
		Nav_AddEdge( nav_down[i].from, nav_down[i].to, NAV_DESCEND, nav_down[i].dir, nav_down[i].cost + 50,
			nav_down[i].ent, 0 );
	}
}

// a player standing this far off p in a direction: 0 safe, 1 would fall a
// good bit, 2 would fall and die
static int Nav_DropAt( const vec3_t p, float dx, float dy ) {
	vec3_t out, down;
	trace_t tr;
	navStep_t step;
	int i;

	VectorSet( out, p[0] + dx, p[1] + dy, p[2] );
	Nav_Trace( &tr, p, out );
	if ( tr.fraction < 1.0f ) {
		return 0;
	}
	VectorCopy( out, down );
	down[2] -= 64;
	Nav_Trace( &tr, out, down );
	// down a slope too steep to stand on, as far as it goes
	for ( i = 0; i < 12 && tr.fraction < 1.0f && !tr.startsolid && tr.plane.normal[2] < 0.7f &&
		p[2] - tr.endpos[2] < 200; i++ ) {
		vec3_t dir;
		VectorSet( dir, tr.plane.normal[0], tr.plane.normal[1], 0 );
		VectorNormalize( dir );
		VectorMA( tr.endpos, 1, tr.plane.normal, down );
		VectorMA( down, 12, dir, out );
		Nav_Trace( &tr, down, out );
		VectorCopy( tr.endpos, out );
		VectorCopy( out, down );
		down[2] -= 64;
		Nav_Trace( &tr, out, down );
	}
	if ( tr.fraction < 1.0f ) {
		// there's no walking out of deep water below a steep bank either
		return Nav_Hurts( tr.endpos ) || ( i && Nav_Deep( tr.endpos ) ) ? 2 : 0;
	}
	return Nav_Land( out, p[2], &step ) ? 1 : 2;
}

// what's right by a node, and what going over it costs for that
static int Nav_Risk( const vec3_t p, int *cost ) {
	int d, risk = 0;

	*cost = 0;
	for ( d = 0; d < 4; d++ ) {
		int dx = nav_dirs[d][0], dy = nav_dirs[d][1];
		int r = Nav_DropAt( p, dx * 18, dy * 18 );
		risk = MAX( risk, r );
		if ( r == 1 ) {
			*cost = MAX( *cost, 4 );
		} else if ( r == 2 ) {
			// the middle of a narrow bridge is better than its edge
			*cost += Nav_DropAt( p, dx * 6, dy * 6 ) ? 80 : Nav_DropAt( p, dx * 12, dy * 12 ) ? 50 : 25;
		}
	}
	// corners count too, where there's an edge at all
	for ( d = 0; d < 4 && risk == 2; d++ ) {
		if ( Nav_DropAt( p, d & 1 ? 12 : -12, d & 2 ? 12 : -12 ) == 2 ) {
			*cost += 20;
		}
	}
	return risk;
}

// walls and drops close by cost something, to keep to the middle of a way
static void Nav_MindWalls( void ) {
	int i, j, cost;

	for ( i = 0; i < nav.numNodes; i++ ) {
		navNode_t *n = &nav.nodes[i];
		int open = 0;
		for ( j = 0; j < n->numEdges; j++ ) {
			open += nav.edges[n->firstEdge + j].type == NAV_WALK;
		}
		if ( open < 8 ) {
			vec3_t p;
			Nav_NodeOrigin( i, p );
			n->risky = Nav_Risk( p, &cost );
			open = open < 6 ? 3 : 2;
			for ( j = 0; j < n->numEdges; j++ ) {
				nav.edges[n->firstEdge + j].cost += MAX( open, cost );
			}
		}
	}
}

// room by p for a jump or fall to go wrong in: is there a drop that kills?
static qboolean Nav_DeadlyBy( const vec3_t p ) {
	int dx, dy;

	for ( dy = -36; dy <= 36; dy += 36 ) {
		for ( dx = -36; dx <= 36; dx += 36 ) {
			if ( ( dx || dy ) && Nav_DropAt( p, dx, dy ) == 2 ) {
				return qtrue;
			}
		}
	}
	return qfalse;
}

// a long fall onto a spot close to a drop that kills takes luck, and so does
// a jump by one
static void Nav_MindFalls( void ) {
	int i, j;

	for ( i = 0; i < nav.numNodes; i++ ) {
		navNode_t *n = &nav.nodes[i];
		int deadly = -1;
		for ( j = 0; j < n->numEdges; j++ ) {
			navEdge_t *e = &nav.edges[n->firstEdge + j];
			vec3_t a, b;
			Nav_NodeOrigin( i, a );
			Nav_NodeOrigin( e->to, b );
			// what can go wrong on the way, next to just walking
			if ( e->type == NAV_CLIMB || e->type == NAV_DESCEND ) {
				e->cost += 150;
			} else if ( e->type == NAV_JUMP ) {
				e->cost += 100;
				if ( deadly < 0 ) {
					deadly = n->risky > 1 || Nav_DeadlyBy( a );
				}
				if ( deadly || Nav_DeadlyBy( b ) ) {
					e->cost += NAV_COST_LUCK;
				}
			} else if ( e->type == NAV_DROP && a[2] - b[2] >= 36 ) {
				e->cost += 100;
				if ( Nav_DeadlyBy( b ) ) {
					e->cost += NAV_COST_LUCK;
				}
			}
		}
	}
}

// nodes close to each other on the map end up close in memory
static int Nav_CompareNodes( const void *a, const void *b ) {
	const navNode_t *na = &nav.nodes[*(const int *)a], *nb = &nav.nodes[*(const int *)b];
	int i;

	for ( i = 0; i < 2; i++ ) {
		if ( na->cell[i] >> 3 != nb->cell[i] >> 3 ) {
			return ( na->cell[i] >> 3 ) - ( nb->cell[i] >> 3 );
		}
	}
	for ( i = 0; i < 2; i++ ) {
		if ( na->cell[i] != nb->cell[i] ) {
			return na->cell[i] - nb->cell[i];
		}
	}
	for ( i = 2; i >= 0; i-- ) {
		if ( na->origin[i] != nb->origin[i] ) {
			return na->origin[i] - nb->origin[i];
		}
	}
	return 0;
}

static void Nav_Sort( void ) {
	static int order[NAV_MAX_NODES], place[NAV_MAX_NODES];
	static navNode_t nodes[NAV_MAX_NODES];
	static navEdge_t edges[NAV_MAX_EDGES];
	int i, j, n = 0;

	for ( i = 0; i < nav.numNodes; i++ ) {
		order[i] = i;
	}
	qsort( order, nav.numNodes, sizeof( order[0] ), Nav_CompareNodes );
	for ( i = 0; i < nav.numNodes; i++ ) {
		place[order[i]] = i;
	}
	memcpy( nodes, nav.nodes, nav.numNodes * sizeof( nodes[0] ) );
	memcpy( edges, nav.edges, nav.numEdges * sizeof( edges[0] ) );
	for ( i = 0; i < nav.numNodes; i++ ) {
		navNode_t *node = &nav.nodes[i];
		*node = nodes[order[i]];
		for ( j = 0; j < node->numEdges; j++ ) {
			nav.edges[n + j] = edges[node->firstEdge + j];
			nav.edges[n + j].to = place[nav.edges[n + j].to];
		}
		node->firstEdge = n;
		n += node->numEdges;
	}
	nav.numEdges = n;
}

// what's worked out from the nodes and edges
static void Nav_Index( void ) {
	int i, j;

	memset( nav.hash, -1, sizeof( nav.hash ) );
	memset( nav.firstIn, 0, sizeof( nav.firstIn ) );
	for ( i = 0; i < nav.numNodes; i++ ) {
		int key = Nav_HashKey( nav.nodes[i].cell[0], nav.nodes[i].cell[1] );
		nav.nodes[i].next = nav.hash[key];
		nav.hash[key] = i;
	}
	for ( i = 0; i < nav.numEdges; i++ ) {
		nav.firstIn[nav.edges[i].to + 1]++;
	}
	for ( i = 0; i < nav.numNodes; i++ ) {
		nav.firstIn[i + 1] += nav.firstIn[i];
	}
	// filling them in moves every start on to the next one's
	for ( i = 0; i < nav.numNodes; i++ ) {
		for ( j = 0; j < nav.nodes[i].numEdges; j++ ) {
			const navEdge_t *e = &nav.edges[nav.nodes[i].firstEdge + j];
			navIn_t *in = &nav.in[nav.firstIn[e->to]++];
			in->from = i;
			in->cost = e->cost;
			in->ent = e->ent;
			in->needs = e->needs;
		}
	}
	for ( i = nav.numNodes; i > 0; i-- ) {
		nav.firstIn[i] = nav.firstIn[i - 1];
	}
	nav.firstIn[0] = 0;
}

qboolean Nav_Valid( void ) {
	return nav.valid && nav.levelStart == level.startTime + 1;
}

/*
==================
Ready-made ones

It takes seconds on an old computer, so maps/<map>.nav has the result for the
maps that come with the game, and what else ai_rob.c has worked out there.
scripts/bake-nav.py makes them. One that's for another version of this, of the
map or of its doors isn't used.
==================
*/

#define NAV_BAKE_MAGIC	0x3156414e	// "NAV1"
// count this up, and make them anew, when anything above would come out
// differently, or what ai_rob.c puts in
#define NAV_BAKE_VERSION 1

typedef struct {
	int		magic, version;
	int		checksum;		// of the map
	int		ents;			// where its doors and breakables are
	int		numNodes, numEdges, numExtra;
} navHeader_t;

static byte nav_extra[1024 * 1024];
static int nav_numExtra;
static byte nav_scratch[NAV_MAX_EDGES * 4];

static void Nav_BakeHeader( navHeader_t *h, char *name, int size ) {
	char map[MAX_QPATH];
	unsigned int ents = nav.numEnts;
	int i, j;

	trap_Cvar_VariableStringBuffer( "mapname", map, sizeof( map ) );
	Com_sprintf( name, size, "maps/%s.nav", map );
	trap_Cvar_VariableStringBuffer( "sv_mapChecksum", map, sizeof( map ) );
	memset( h, 0, sizeof( *h ) );
	h->magic = NAV_BAKE_MAGIC;
	h->version = NAV_BAKE_VERSION;
	h->checksum = atoi( map );
	for ( i = 0; i < nav.numEnts; i++ ) {
		for ( j = 0; j < 3; j++ ) {
			ents = ents * 31 + (int)floor( nav_entMins[i][j] + 0.5f );
			ents = ents * 31 + (int)floor( nav_entMaxs[i][j] + 0.5f );
		}
	}
	h->ents = ents;
}

void Nav_Bake( const byte *extra, int numExtra ) {
	navHeader_t h;
	fileHandle_t f;
	char name[MAX_QPATH];
	short last[3] = { 0 };
	short *s = (short *)nav_scratch;
	int *to = (int *)nav_scratch;
	int i, j;

	Nav_BakeHeader( &h, name, sizeof( name ) );
	h.numNodes = nav.numNodes;
	h.numEdges = nav.numEdges;
	h.numExtra = numExtra;
	trap_FS_FOpenFile( name, &f, FS_WRITE );
	if ( !f ) {
		G_Printf( "Can't write %s\n", name );
		return;
	}
	trap_FS_Write( &h, sizeof( h ), f );
	// one thing after the other, as differences, which packs best
	for ( j = 0; j < 3; j++ ) {
		for ( i = 0; i < nav.numNodes; i++ ) {
			s[i] = nav.nodes[i].origin[j] - last[j];
			last[j] = nav.nodes[i].origin[j];
		}
		trap_FS_Write( s, nav.numNodes * sizeof( s[0] ), f );
	}
	for ( i = 0; i < nav.numNodes; i++ ) {
		s[i] = nav.nodes[i].numEdges | nav.nodes[i].risky << 8;
	}
	trap_FS_Write( s, nav.numNodes * sizeof( s[0] ), f );
	for ( i = 0; i < nav.numNodes; i++ ) {
		for ( j = 0; j < nav.nodes[i].numEdges; j++ ) {
			int e = nav.nodes[i].firstEdge + j;
			to[e] = (int)nav.edges[e].to - i;
		}
	}
	trap_FS_Write( to, nav.numEdges * sizeof( to[0] ), f );
	for ( i = 0; i < nav.numEdges; i++ ) {
		s[i] = nav.edges[i].cost;
	}
	trap_FS_Write( s, nav.numEdges * sizeof( s[0] ), f );
	for ( i = 0; i < nav.numEdges; i++ ) {
		nav_scratch[i] = nav.edges[i].type | nav.edges[i].dir << 4 | nav.edges[i].needs << 6;
	}
	trap_FS_Write( nav_scratch, nav.numEdges, f );
	for ( i = 0; i < nav.numEdges; i++ ) {
		nav_scratch[i] = nav.edges[i].ent;
	}
	trap_FS_Write( nav_scratch, nav.numEdges, f );
	trap_FS_Write( extra, numExtra, f );
	trap_FS_FCloseFile( f );
	G_Printf( "Wrote %s\n", name );
}

static qboolean Nav_Load( void ) {
	navHeader_t want, h;
	fileHandle_t f;
	char name[MAX_QPATH];
	short last[3] = { 0 };
	const short *s = (const short *)nav_scratch;
	const int *to = (const int *)nav_scratch;
	int i, j, n, len;

	nav_numExtra = 0;
	Nav_BakeHeader( &want, name, sizeof( name ) );
	len = trap_FS_FOpenFile( name, &f, FS_READ );
	if ( !f ) {
		return qfalse;
	}
	memset( &h, 0, sizeof( h ) );
	if ( len > (int)sizeof( h ) ) {
		trap_FS_Read( &h, sizeof( h ), f );
	}
	if ( h.magic != want.magic || h.version != want.version || h.checksum != want.checksum || h.ents != want.ents ||
		h.numNodes <= 0 || h.numNodes > NAV_MAX_NODES || h.numEdges < 0 || h.numEdges > NAV_MAX_EDGES ||
		h.numExtra < 0 || h.numExtra > (int)sizeof( nav_extra ) ||
		len != (int)sizeof( h ) + h.numNodes * 8 + h.numEdges * 8 + h.numExtra ) {
		G_Printf( "%s is for something else\n", name );
		trap_FS_FCloseFile( f );
		return qfalse;
	}
	for ( j = 0; j < 3; j++ ) {
		trap_FS_Read( nav_scratch, h.numNodes * 2, f );
		for ( i = 0; i < h.numNodes; i++ ) {
			nav.nodes[i].origin[j] = last[j] += s[i];
		}
	}
	trap_FS_Read( nav_scratch, h.numNodes * 2, f );
	for ( i = n = 0; i < h.numNodes; i++ ) {
		navNode_t *node = &nav.nodes[i];
		node->cell[0] = Nav_Cell( node->origin[0] );
		node->cell[1] = Nav_Cell( node->origin[1] );
		node->numEdges = s[i] & 255;
		node->risky = s[i] >> 8 & 255;
		node->firstEdge = n;
		n += node->numEdges;
	}
	if ( n != h.numEdges ) {
		trap_FS_FCloseFile( f );
		return qfalse;
	}
	trap_FS_Read( nav_scratch, h.numEdges * 4, f );
	for ( i = 0; i < h.numNodes; i++ ) {
		for ( j = 0; j < nav.nodes[i].numEdges; j++ ) {
			n = nav.nodes[i].firstEdge + j;
			if ( i + to[n] < 0 || i + to[n] >= h.numNodes ) {
				trap_FS_FCloseFile( f );
				return qfalse;
			}
			nav.edges[n].to = i + to[n];
		}
	}
	trap_FS_Read( nav_scratch, h.numEdges * 2, f );
	for ( i = 0; i < h.numEdges; i++ ) {
		nav.edges[i].cost = s[i];
	}
	trap_FS_Read( nav_scratch, h.numEdges, f );
	for ( i = 0; i < h.numEdges; i++ ) {
		nav.edges[i].type = nav_scratch[i] & 15;
		nav.edges[i].dir = nav_scratch[i] >> 4 & 3;
		nav.edges[i].needs = nav_scratch[i] >> 6;
	}
	trap_FS_Read( nav_scratch, h.numEdges, f );
	for ( i = 0; i < h.numEdges; i++ ) {
		nav.edges[i].ent = MIN( nav_scratch[i], nav.numEnts );
	}
	trap_FS_Read( nav_extra, h.numExtra, f );
	trap_FS_FCloseFile( f );
	nav.numNodes = h.numNodes;
	nav.numEdges = h.numEdges;
	nav_numExtra = h.numExtra;
	return qtrue;
}

// what was given to Nav_Bake; 0 when this wasn't ready-made
int Nav_Extra( const byte **extra ) {
	*extra = nav_extra;
	return nav_numExtra;
}

qboolean Nav_Init( void ) {
	int i, start = trap_Milliseconds(), nodes;

	if ( nav.levelStart == level.startTime + 1 ) {
		return nav.valid;
	}
	nav.levelStart = level.startTime + 1;
	nav.valid = nav.overflow = qfalse;
	nav.numNodes = nav.numEdges = nav.numEnts = 0;
	nav_numHurt = nav_numMovers = nav_numDown = 0;
	memset( nav.hash, -1, sizeof( nav.hash ) );

	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->classname || !ent->r.linked ) {
			continue;
		}
		if ( ( Nav_IsDoor( ent ) || Nav_IsBreakable( ent ) ) && nav.numEnts < NAV_MAX_ENTS ) {
			VectorCopy( ent->r.absmin, nav_entMins[nav.numEnts] );
			VectorCopy( ent->r.absmax, nav_entMaxs[nav.numEnts] );
			nav.ents[nav.numEnts++] = i;
		} else if ( Nav_Moves( ent ) && nav_numMovers < ARRAY_LEN( nav_movers ) ) {
			nav_movers[nav_numMovers++] = i;
		} else if ( !Q_stricmp( ent->classname, "trigger_hurt" ) && nav_numHurt < ARRAY_LEN( nav_hurt ) ) {
			VectorCopy( ent->r.absmin, nav_hurt[nav_numHurt].mins );
			VectorCopy( ent->r.absmax, nav_hurt[nav_numHurt].maxs );
			nav_numHurt++;
		}
	}
	if ( !trap_Cvar_VariableIntegerValue( "bot_navbake" ) && Nav_Load() ) {
		Nav_Index();
		nav.valid = qtrue;
		G_Printf( "Bot navigation: %d nodes, ready-made, %d msec\n", nav.numNodes, trap_Milliseconds() - start );
		return qtrue;
	}
	nav.numNodes = nav.numEdges = 0;
	memset( nav.hash, -1, sizeof( nav.hash ) );
	for ( i = 0; i < nav_numMovers; i++ ) {
		trap_UnlinkEntity( &g_entities[nav_movers[i]] );
	}
	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->classname && ( strstr( ent->classname, "info_player" ) || strstr( ent->classname, "team_CTF" ) ||
			ent->s.eType == ET_ITEM ) ) {
			Nav_Seed( ent->s.origin );
		}
	}
	for ( nodes = 0; nodes < nav.numNodes && !nav.overflow; nodes++ ) {
		Nav_Expand( nodes );
	}
	for ( i = 0; i < nav_numMovers; i++ ) {
		trap_LinkEntity( &g_entities[nav_movers[i]] );
	}
	Nav_AddDescents();
	Nav_MindWalls();
	Nav_MindFalls();
	Nav_Sort();
	Nav_Index();
	nav.valid = nav.numNodes > 0 && !nav.overflow;
	G_Printf( "Bot navigation: %d nodes, %d edges, %d msec%s\n", nav.numNodes, nav.numEdges, trap_Milliseconds() - start,
		nav.overflow ? ", out of room" : "" );
	return nav.valid;
}

/*
==================
Looking things up
==================
*/

int Nav_NumNodes( void ) {
	return nav.numNodes;
}

void Nav_NodeOrigin( int node, vec3_t out ) {
	VectorSet( out, nav.nodes[node].origin[0], nav.nodes[node].origin[1], nav.nodes[node].origin[2] );
}

int Nav_Edges( int node, const navEdge_t **edges ) {
	*edges = &nav.edges[nav.nodes[node].firstEdge];
	return nav.nodes[node].numEdges;
}

int Nav_EdgeEntity( const navEdge_t *edge ) {
	return edge->ent ? nav.ents[edge->ent - 1] : ENTITYNUM_NONE;
}

int Nav_NodesInBox( const vec3_t mins, const vec3_t maxs, int *list, int max ) {
	int cx, cy, i, n = 0;

	for ( cy = Nav_Cell( mins[1] ); cy <= Nav_Cell( maxs[1] ); cy++ ) {
		for ( cx = Nav_Cell( mins[0] ); cx <= Nav_Cell( maxs[0] ); cx++ ) {
			for ( i = nav.hash[Nav_HashKey( cx, cy )]; i >= 0 && n < max; i = nav.nodes[i].next ) {
				navNode_t *node = &nav.nodes[i];
				if ( node->cell[0] == cx && node->cell[1] == cy && node->origin[0] >= mins[0] &&
					node->origin[0] <= maxs[0] && node->origin[1] >= mins[1] && node->origin[1] <= maxs[1] &&
					node->origin[2] >= mins[2] && node->origin[2] <= maxs[2] ) {
					list[n++] = i;
				}
			}
		}
	}
	return n;
}

// the node to start from for somebody at origin, or -1
int Nav_NodeAt( const vec3_t origin, int passent ) {
	int list[256], n, i, best = -1;
	float bestScore = 1e9f;
	vec3_t mins, maxs;

	VectorSet( mins, origin[0] - 40, origin[1] - 40, origin[2] - 72 );
	VectorSet( maxs, origin[0] + 40, origin[1] + 40, origin[2] + 30 );
	n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
	for ( i = 0; i < n; i++ ) {
		vec3_t p, a;
		trace_t tr;
		float score;

		Nav_NodeOrigin( list[i], p );
		score = Distance( p, origin ) + 2 * fabs( p[2] - origin[2] );
		if ( score >= bestScore ) {
			continue;
		}
		VectorCopy( origin, a );
		a[2] = MAX( a[2], p[2] ) + 8;
		p[2] = a[2];
		trap_Trace( &tr, a, NULL, NULL, p, passent, MASK_SOLID );
		if ( tr.fraction < 1.0f ) {
			continue;
		}
		bestScore = score;
		best = list[i];
	}
	return best;
}

/*
==================
Doors and breakables
==================
*/

// is it as it was at the start of the round?
static qboolean Nav_EntInPlace( int entnum ) {
	gentity_t *ent = &g_entities[entnum];

	if ( !ent->inuse || !ent->r.linked ) {
		return qfalse;
	}
	if ( Nav_IsBreakable( ent ) ) {
		return ent->takedamage && ent->health > 0 && !( ent->flags & EF_BROKEN );
	}
	return ent->moverState == MOVER_POS1;
}

/*
Is a player at p over a trapdoor that's shut, or would be? Returns its entity.
*/
int Nav_HatchAt( const vec3_t p ) {
	int i;

	for ( i = 0; i < nav.numEnts; i++ ) {
		gentity_t *ent = &g_entities[nav.ents[i]];
		vec3_t size;
		if ( Nav_IsBreakable( ent ) || !ent->inuse ) {
			continue;
		}
		VectorSubtract( nav_entMaxs[i], nav_entMins[i], size );
		if ( size[2] < 24 && size[0] > 30 && size[1] > 30 &&
			p[0] + 15 > nav_entMins[i][0] && p[0] - 15 < nav_entMaxs[i][0] &&
			p[1] + 15 > nav_entMins[i][1] && p[1] - 15 < nav_entMaxs[i][1] &&
			p[2] - 24 < nav_entMaxs[i][2] + 4 && p[2] + 32 > nav_entMins[i][2] ) {
			return nav.ents[i];
		}
	}
	return ENTITYNUM_NONE;
}

int Nav_NumEnts( void ) {
	return nav.numEnts;
}

// the nth door or breakable
int Nav_Ent( int n ) {
	return nav.ents[n];
}

int Nav_EntityStamp( void ) {
	int i, stamp = 17;

	for ( i = 0; i < nav.numEnts; i++ ) {
		if ( Nav_IsBreakable( &g_entities[nav.ents[i]] ) ) {
			stamp = stamp * 31 + ( Nav_EntInPlace( nav.ents[i] ) ? i + 1 : 0 );
		}
	}
	return stamp;
}

#define NAV_COST_DOOR	60
#define NAV_COST_SHOOT	250

// what an edge costs as things are; NAV_FAR when there's no way
// shooting a breakable to pieces with a pistol
int Nav_ShootTime( int entnum ) {
	return NAV_COST_SHOOT + MAX( g_entities[entnum].health, 0 ) * 8;
}

int Nav_EdgeCost( const navEdge_t *edge, int dynamite ) {
	int entnum;
	gentity_t *ent;

	if ( !edge->ent ) {
		return edge->cost;
	}
	entnum = nav.ents[edge->ent - 1];
	ent = &g_entities[entnum];
	if ( Nav_IsDoor( ent ) ) {
		return edge->needs ? NAV_FAR : edge->cost + NAV_COST_DOOR;
	}
	if ( !Nav_EntInPlace( entnum ) ) {
		return edge->needs ? NAV_FAR : edge->cost;
	}
	if ( edge->needs ) {
		return edge->cost;
	}
	if ( ent->s.weapon == WP_DYNAMITE ) {
		return dynamite == NAV_FAR ? NAV_FAR : edge->cost + dynamite;
	}
	// boards that take a lot of shooting are quicker blown up
	return edge->cost + MIN( dynamite, Nav_ShootTime( entnum ) );
}

/*
==================
Searching
==================
*/

#define NAV_BUCKETS		8192
static int nav_bucket[NAV_BUCKETS];
// what's in the buckets: a node is in there again each time a shorter way to it
// turns up, and skipped when the time isn't what it was
static struct { int node, next; } nav_queue[65536];
static int nav_queueFree, nav_queueUsed;

static void Nav_Queue( unsigned short *time, int node, int t ) {
	int at = nav_queueFree, b = t % NAV_BUCKETS;

	if ( at >= 0 ) {
		nav_queueFree = nav_queue[at].next;
	} else if ( nav_queueUsed < ARRAY_LEN( nav_queue ) ) {
		at = nav_queueUsed++;
	} else {
		return;		// never seen more than a few thousand
	}
	time[node] = t;
	nav_queue[at].node = node;
	nav_queue[at].next = nav_bucket[b];
	nav_bucket[b] = at;
}

static int nav_avoid[2048], nav_numAvoid;

void Nav_Avoid( const vec3_t at, float radius ) {
	vec3_t mins, maxs;

	nav_numAvoid = 0;
	if ( at ) {
		VectorAdd( at, tv( -radius, -radius, -56 ), mins );
		VectorAdd( at, tv( radius, radius, 56 ), maxs );
		nav_numAvoid = Nav_NodesInBox( mins, maxs, nav_avoid, ARRAY_LEN( nav_avoid ) );
	}
}

void Nav_AvoidEntity( int entnum, float space ) {
	static int list[ARRAY_LEN( nav_avoid )];
	gentity_t *ent = &g_entities[entnum];
	vec3_t mins, maxs, p;
	int i, n;

	nav_numAvoid = 0;
	VectorAdd( ent->r.absmin, tv( -space - 1, -space - 1, -33 ), mins );
	VectorAdd( ent->r.absmax, tv( space + 1, space + 1, 25 ), maxs );
	n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
	for ( i = 0; i < n; i++ ) {
		Nav_NodeOrigin( list[i], p );
		VectorAdd( p, tv( -space, -space, -6 ), mins );
		VectorAdd( p, tv( space, space, 32 ), maxs );
		if ( trap_EntityContact( mins, maxs, ent ) ) {
			nav_avoid[nav_numAvoid++] = list[i];
		}
	}
}

qboolean Nav_Avoided( int node ) {
	int i;

	for ( i = 0; i < nav_numAvoid; i++ ) {
		if ( nav_avoid[i] == node ) {
			return qtrue;
		}
	}
	return qfalse;
}

// times to get out, once known: then nobody goes where there's no way out
// from, except through what has to be blown up
static const unsigned short *nav_out;

void Nav_NoDeadEnds( const unsigned short *out ) {
	nav_out = out;
}

static qboolean Nav_DeadEnd( int from, int to, int ent ) {
	int i;

	if ( !nav_out || ent || nav_out[to] < NAV_FAR || nav_out[from] >= NAV_FAR ) {
		return qfalse;
	}
	// in a closed door that's to be blown up, out to the other side of it
	for ( i = nav.firstIn[from]; i < nav.firstIn[from + 1]; i++ ) {
		if ( nav.in[i].ent ) {
			return qfalse;
		}
	}
	return qtrue;
}

// extra time for going over each node, to have bots go another way; NULL for none
static const byte *nav_bias;

void Nav_Bias( const byte *extra ) {
	nav_bias = extra;
}

static int nav_busy;

qboolean Nav_Busy( void ) {
	return nav_busy == level.time;
}

void Nav_Fill( unsigned short *time, const navGoal_t *goals, int numGoals, qboolean from, int dynamite, int until ) {
	int i, t, idle = 0;
	int costOf[NAV_MAX_ENTS + 1][2];

	if ( until >= 3000 ) {
		nav_busy = level.time;
	}

	memset( time, 0xff, nav.numNodes * sizeof( *time ) );
	memset( nav_bucket, -1, sizeof( nav_bucket ) );
	nav_queueFree = -1;
	nav_queueUsed = 0;
	for ( i = 0; i < nav_numAvoid; i++ ) {
		time[nav_avoid[i]] = 0;
	}
	// the cost of each door, which there are far fewer of than edges
	for ( i = 0; i <= nav.numEnts; i++ ) {
		navEdge_t e;
		memset( &e, 0, sizeof( e ) );
		e.ent = i;
		costOf[i][0] = Nav_EdgeCost( &e, dynamite );
		e.needs = 1;
		costOf[i][1] = Nav_EdgeCost( &e, dynamite );
	}
	for ( i = 0; i < numGoals; i++ ) {
		if ( nav_numAvoid ) {
			time[goals[i].node] = NAV_FAR;
		}
		if ( goals[i].cost < time[goals[i].node] && goals[i].cost < NAV_BUCKETS ) {
			Nav_Queue( time, goals[i].node, goals[i].cost );
		}
	}
	until = MIN( until, NAV_FAR - 1 );
	for ( t = 0; t <= until && idle <= NAV_BUCKETS; t++, idle++ ) {
		int at;
		while ( ( at = nav_bucket[t % NAV_BUCKETS] ) >= 0 ) {
			int node = nav_queue[at].node, n;
			nav_bucket[t % NAV_BUCKETS] = nav_queue[at].next;
			nav_queue[at].next = nav_queueFree;
			nav_queueFree = at;
			idle = 0;
			if ( time[node] != t ) {
				continue;
			}
			n = from ? nav.nodes[node].numEdges : nav.firstIn[node + 1] - nav.firstIn[node];
			for ( i = 0; i < n; i++ ) {
				int other, c, nt;
				if ( from ) {
					const navEdge_t *edge = &nav.edges[nav.nodes[node].firstEdge + i];
					other = edge->to;
					nt = t + edge->cost;
					if ( nt >= time[other] ) {
						continue;
					}
					c = costOf[edge->ent][edge->needs];
					if ( c >= NAV_FAR || Nav_DeadEnd( node, other, edge->ent ) ) {
						continue;
					}
				} else {
					const navIn_t *in = &nav.in[nav.firstIn[node] + i];
					other = in->from;
					nt = t + in->cost;
					if ( nt >= time[other] ) {
						continue;
					}
					c = costOf[in->ent][in->needs];
					if ( c >= NAV_FAR || Nav_DeadEnd( other, node, in->ent ) ) {
						continue;
					}
				}
				nt += c + ( nav_bias ? nav_bias[from ? node : other] : 0 );
				if ( nt < time[other] && nt <= until ) {
					Nav_Queue( time, other, nt );
				}
			}
		}
	}
	// leftovers in the buckets are past the limit
	for ( i = 0; i < nav_numAvoid; i++ ) {
		int j;
		time[nav_avoid[i]] = NAV_FAR;
		for ( j = 0; j < numGoals; j++ ) {
			if ( goals[j].node == nav_avoid[i] ) {
				time[nav_avoid[i]] = goals[j].cost;
			}
		}
	}
}

const navEdge_t *Nav_Next( const unsigned short *time, int node, int dynamite ) {
	const navEdge_t *edges, *best = NULL;
	int n = Nav_Edges( node, &edges ), i, bestTime = NAV_FAR;

	for ( i = 0; i < n; i++ ) {
		int c, t = time[edges[i].to];
		if ( t >= time[node] || Nav_DeadEnd( node, edges[i].to, edges[i].ent ) ) {
			continue;
		}
		c = Nav_EdgeCost( &edges[i], dynamite );
		if ( c < NAV_FAR && c + t < bestTime ) {
			bestTime = c + t;
			best = &edges[i];
		}
	}
	return best;
}

static int Nav_InCost( const navIn_t *in, int dynamite ) {
	navEdge_t e;

	memset( &e, 0, sizeof( e ) );
	e.cost = in->cost;
	e.ent = in->ent;
	e.needs = in->needs;
	return Nav_EdgeCost( &e, dynamite );
}

int Nav_PathTo( const unsigned short *time, int node, int dynamite, int *path, int max ) {
	int n = 0, i, rev = node;

	if ( time[node] >= NAV_FAR ) {
		return 0;
	}
	// how long it is, then again to fill it in from the back
	for ( n = 1; time[rev] > 0; n++ ) {
		int prev = -1;
		for ( i = nav.firstIn[rev]; i < nav.firstIn[rev + 1]; i++ ) {
			int from = nav.in[i].from, c = Nav_InCost( &nav.in[i], dynamite );
			if ( time[from] < time[rev] && c < NAV_FAR && time[from] + c <= time[rev] &&
				!Nav_DeadEnd( from, rev, nav.in[i].ent ) ) {
				prev = from;
				break;
			}
		}
		if ( prev < 0 ) {
			break;
		}
		rev = prev;
	}
	rev = node;
	for ( i = n - 1; i >= 0; i-- ) {
		int j;
		if ( i < max ) {
			path[i] = rev;
		}
		for ( j = nav.firstIn[rev]; j < nav.firstIn[rev + 1]; j++ ) {
			int from = nav.in[j].from, c = Nav_InCost( &nav.in[j], dynamite );
			if ( time[from] < time[rev] && c < NAV_FAR && time[from] + c <= time[rev] &&
				!Nav_DeadEnd( from, rev, nav.in[j].ent ) ) {
				rev = from;
				break;
			}
		}
	}
	return MIN( n, max );
}

qboolean Nav_Risky( int node ) {
	return nav.nodes[node].risky > 1;
}

const navEdge_t *Nav_EdgeBetween( int a, int b ) {
	const navEdge_t *edges, *best = NULL;
	int n = Nav_Edges( a, &edges ), i;

	// down a ladder rather than a jump beside it
	for ( i = 0; i < n; i++ ) {
		if ( edges[i].to == b && ( !best || edges[i].cost < best->cost ) ) {
			best = &edges[i];
		}
	}
	return best;
}

qboolean Nav_Straight( const vec3_t a, const vec3_t b, int passent ) {
	static const vec3_t mins = { -15, -15, -4 }, maxs = { 15, 15, 32 };
	trace_t tr;
	float len = sqrt( Square( b[0] - a[0] ) + Square( b[1] - a[1] ) ), at, z = a[2];

	trap_Trace( &tr, a, mins, maxs, b, passent, MASK_PLAYERSOLID | CONTENTS_MOVER );
	if ( tr.fraction < 1.0f || tr.startsolid ) {
		return qfalse;
	}
	for ( at = NAV_GRID / 2; at < len; at += NAV_GRID / 2 ) {
		float f = at / len, x = a[0] + f * ( b[0] - a[0] ), y = a[1] + f * ( b[1] - a[1] );
		int cx = Nav_Cell( x ), cy = Nav_Cell( y ), i;

		for ( i = nav.hash[Nav_HashKey( cx, cy )]; i >= 0; i = nav.nodes[i].next ) {
			navNode_t *n = &nav.nodes[i];
			if ( n->cell[0] == cx && n->cell[1] == cy && fabs( n->origin[2] - z ) <= NAV_STEP ) {
				if ( n->risky > 1 ) {
					return qfalse;	// those one by one
				}
				z = n->origin[2];
				break;
			}
		}
		if ( i < 0 ) {
			return qfalse;
		}
	}
	if ( fabs( z - b[2] ) > NAV_STEP + 2 ) {
		return qfalse;
	}
	// nodes are some way apart, and it may be too steep between them
	z = a[2];
	for ( at = NAV_GRID / 2; at < len; at += NAV_GRID / 2 ) {
		float f = at / len;
		vec3_t up, down;
		VectorSet( up, a[0] + f * ( b[0] - a[0] ), a[1] + f * ( b[1] - a[1] ), z + NAV_STEP );
		VectorCopy( up, down );
		down[2] -= NAV_STEP * 2 + 10;
		trap_Trace( &tr, up, nav_mins, nav_maxs, down, passent, NAV_MASK );
		if ( tr.startsolid ) {
			continue;		// a low ceiling
		}
		if ( tr.fraction >= 1.0f || tr.plane.normal[2] < 0.7f ) {
			return qfalse;
		}
		z = tr.endpos[2];
	}
	return qtrue;
}
