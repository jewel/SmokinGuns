/*
===========================================================================
Robbing the bank

What Bank Robbery bots do on the robbers' side: find the way to the gold
and out on the map's navigation graph (ai_nav.c), blow the doors on it that
only dynamite opens, and run for an escape. ai_br.c decides when a bot is
to get on with this rather than fight. Defenders (ai_guard.c) walk with this too.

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

#define ROB_MAX_VAULTS	4
#define ROB_MAX_DOORS	16
#define ROB_MAX_GOALS	1024
// hundredths of a second to light a stick and get back from it
#define ROB_COST_BREACH	1200
// eye height gained at the top of a jump, a little short of it
#define ROB_JUMP_HEIGHT	44.0f
// how far from a door's surface to throw from: further off it bounces back
#define ROB_THROW_RANGE	90.0f

typedef struct {
	int				money;		// the gold's entity
	vec3_t			origin;
	int				numGoals;
	navGoal_t		goals[ROB_MAX_GOALS];	// nodes to pick it up from
	int				blocker[ROB_MAX_GOALS];	// the door of the safe in between, or ENTITYNUM_NONE
	unsigned short	time[NAV_MAX_NODES];
} robVault_t;

typedef struct {
	int				door;
	int				stamp;		// how the other doors were
	int				filled;		// time is up to date
	qboolean		old;		// they were filled before something changed
	int				tryTime;	// when to look again, without any
	int				used;		// last time
	int				numGoals;
	navGoal_t		goals[ROB_MAX_GOALS];	// nodes to throw from
	unsigned short	time[NAV_MAX_NODES];
} robDoor_t;

static struct {
	qboolean		valid;
	int				levelStart;
	int				blast;						// the round dynamite was last lit in
	int				stamp;
	int				refresh;		// vault to bring up to date next
	int				numVaults;
	robVault_t		vaults[ROB_MAX_VAULTS];
	int				numDoors;
	robDoor_t		doors[ROB_MAX_DOORS];
	int				numEscapes;
	navGoal_t		escapes[ROB_MAX_GOALS * 4];
	qboolean		leap[ROB_MAX_GOALS * 4];		// from that one it takes a jump into it
	vec3_t			leapTo[ROB_MAX_GOALS * 4];
	int				leapInto[ROB_MAX_GOALS * 4];
	unsigned short	escapeTime[NAV_MAX_NODES];
	int				round;			// when the current one started
	int				vault;			// the one to go for in it
	byte			used[NAV_MAX_NODES];	// where the robbers went
	byte			bias[NAV_MAX_NODES];	// to keep off where they went before
	byte			trouble[NAV_MAX_NODES];	// and where they got stuck or fell
	byte			extra[NAV_MAX_NODES];	// both of them
} rob;

/*
==================
The way there and out
==================
*/

static qboolean Rob_IsBreakable( int entnum ) {
	return entnum >= MAX_CLIENTS && entnum < ENTITYNUM_WORLD && g_entities[entnum].inuse &&
		g_entities[entnum].classname && !Q_stricmp( g_entities[entnum].classname, "func_breakable" );
}

static qboolean Rob_Intact( int door ) {
	gentity_t *ent = &g_entities[door];
	return ent->takedamage && ent->health > 0 && !( ent->flags & EF_BROKEN );
}

// lies flat, like a trapdoor or a lid
static qboolean Rob_IsHatch( int door ) {
	gentity_t *ent = &g_entities[door];
	vec3_t size;

	VectorSubtract( ent->r.absmax, ent->r.absmin, size );
	return size[2] < size[0] && size[2] < size[1];
}

/*
Can the gold be picked up from p? Returns the door of the safe that's in
the way, ENTITYNUM_NONE for nothing, or -1 for no.
*/
static int Rob_GoldFrom( const vec3_t p, const vec3_t gold ) {
	vec3_t hand;
	trace_t tr;

	// as G_TouchTriggers
	if ( fabs( p[2] - gold[2] ) > 35 || Square( p[0] - gold[0] ) + Square( p[1] - gold[1] ) > Square( 51 ) ) {
		return -1;
	}
	VectorSet( hand, p[0], p[1], gold[2] );
	trap_Trace( &tr, hand, NULL, NULL, gold, ENTITYNUM_NONE, ( MASK_SHOT & ~CONTENTS_BODY ) | CONTENTS_MOVER );
	if ( tr.fraction >= 1.0f && !tr.startsolid ) {
		return ENTITYNUM_NONE;
	}
	return Rob_IsBreakable( tr.entityNum ) ? tr.entityNum : -1;
}

/*
Does a stick going off at p blow the door? As G_RadiusDamage has it, but with
the weakest stick there is.
*/
static qboolean Rob_Blows( const vec3_t p, int door ) {
	gentity_t *ent = &g_entities[door];
	vec3_t mid, to;
	trace_t tr;
	float d = 0;
	int i;

	for ( i = 0; i < 3; i++ ) {
		d += Square( MAX( 0, MAX( ent->r.absmin[i] - p[i], p[i] - ent->r.absmax[i] ) ) );
	}
	// a door that's too strong for one stick takes a second
	if ( 600 * ( 1 - ( sqrt( d ) + 8 ) / 200 ) < MIN( ent->health, 450 ) ) {
		return qfalse;
	}
	VectorAdd( ent->r.absmin, ent->r.absmax, mid );
	VectorScale( mid, 0.5f, mid );
	for ( i = 0; i < 5; i++ ) {
		VectorCopy( mid, to );
		if ( i ) {
			to[0] += i & 1 ? 15 : -15;
			to[1] += i & 2 ? 15 : -15;
			to[2] += 15;
		}
		trap_Trace( &tr, p, NULL, NULL, to, ENTITYNUM_NONE, MASK_SOLID );
		if ( tr.fraction >= 1.0f || ( !i && tr.entityNum == door ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static qboolean Rob_CanThrow( const vec3_t eye, const vec3_t spot, int door, int passent ) {
	trace_t tr;

	trap_Trace( &tr, eye, NULL, NULL, spot, passent, MASK_SOLID );
	if ( tr.startsolid ) {
		return qfalse;
	}
	// a counter or sill just short of the spot stops the stick close
	// enough; the underside of one doesn't
	return tr.fraction >= 1.0f || tr.entityNum == door ||
		( Distance( tr.endpos, spot ) <= 24 && tr.plane.normal[2] >= -0.5f && Rob_Blows( tr.endpos, door ) );
}

/*
Where to throw a stick from origin for it to blow the door, and does it take
a jump to get it there?
*/
static qboolean Rob_ThrowSpot( const vec3_t origin, int door, int passent, vec3_t out, qboolean *jump ) {
	static const vec3_t pmins = { -15, -15, -24 }, pmaxs = { 15, 15, 32 };
	gentity_t *ent = &g_entities[door];
	vec3_t eye, end;
	trace_t tr;
	int i, k;
	qboolean canJump;

	*jump = qfalse;
	VectorCopy( origin, eye );
	eye[2] += ROB_JUMP_HEIGHT;
	trap_Trace( &tr, origin, pmins, pmaxs, eye, passent, MASK_PLAYERSOLID );
	canJump = tr.fraction >= 1.0f;
	eye[2] = origin[2] + DEFAULT_VIEWHEIGHT;

	// right in front of it; a lid, from above
	for ( k = Rob_IsHatch( door ) && origin[2] - 24 > ent->r.absmax[2] - 16 ? -1 : 0; k < 4; k++ ) {
		float gap, dist = 0;
		int axis = k < 0 ? 2 : k >> 1;
		qboolean far = qfalse;

		for ( i = 0; i < 3; i++ ) {
			float lo = ent->r.absmin[i], hi = ent->r.absmax[i], mid = ( lo + hi ) * 0.5f;
			out[i] = Com_Clamp( MIN( lo + 4, mid ), MAX( hi - 4, mid ), origin[i] );
			if ( i != axis && i < 2 && ( lo > origin[i] + 19 || hi < origin[i] - 19 ) ) {
				far = qtrue;	// off past a corner
			}
			dist += i < 2 ? Square( MAX( 0, MAX( lo - origin[i], origin[i] - hi ) ) ) : 0;
		}
		if ( dist > Square( ROB_THROW_RANGE ) || ent->r.absmin[2] - origin[2] - 32 > ( axis == 2 ? 40 : 96 ) ||
			origin[2] - 24 - ent->r.absmax[2] > 80 ) {
			continue;
		}
		if ( axis == 2 ) {
			out[2] = ent->r.absmax[2] + 8;
		} else {
			gap = k & 1 ? origin[axis] - ent->r.absmax[axis] : ent->r.absmin[axis] - origin[axis];
			if ( far || gap < 4 ) {
				continue;
			}
			out[axis] = k & 1 ? ent->r.absmax[axis] + 8 : ent->r.absmin[axis] - 8;
			// it comes to rest on the floor, or on whatever the door stands on
			out[2] = MAX( MIN( out[2], origin[2] ), ent->r.absmin[2] + 8 );
			VectorCopy( out, end );
			end[2] -= 128;
			trap_Trace( &tr, out, NULL, NULL, end, door, MASK_SOLID );
			if ( !tr.startsolid && tr.fraction < 1.0f ) {
				VectorCopy( tr.endpos, out );
				out[2] += 8;
			}
		}
		if ( ( trap_PointContents( out, door ) & CONTENTS_SOLID ) || !Rob_Blows( out, door ) ) {
			continue;
		}
		if ( Rob_CanThrow( eye, out, door, passent ) ) {
			return qtrue;
		}
		if ( canJump ) {
			eye[2] += ROB_JUMP_HEIGHT;
			if ( Rob_CanThrow( eye, out, door, passent ) ) {
				*jump = qtrue;
				return qtrue;
			}
			eye[2] -= ROB_JUMP_HEIGHT;
		}
	}
	// or on the floor nearby
	for ( i = 0; i < 9; i++ ) {
		VectorCopy( origin, out );
		out[2] -= 4;
		if ( i < 8 ) {
			out[0] += cos( i * M_PI / 4 ) * 36;
			out[1] += sin( i * M_PI / 4 ) * 36;
		}
		trap_Trace( &tr, origin, NULL, NULL, out, passent, MASK_SOLID );
		if ( tr.fraction < 1.0f ) {
			continue;
		}
		VectorCopy( out, end );
		end[2] -= 64;
		trap_Trace( &tr, out, NULL, NULL, end, passent, MASK_SOLID );
		VectorCopy( tr.endpos, out );
		out[2] += 2;
		if ( tr.fraction < 1.0f && Rob_Blows( out, door ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// where a stick thrown from origin with this aim comes to rest; as
// weapon_dynamite_fire, G_RunMissile and G_BounceMissile have it. qfalse when
// the hand is too far into a wall to throw at all.
static qboolean Rob_StickLands( const vec3_t origin, const vec3_t aim, float turn, int passent, vec3_t out ) {
	static const vec3_t mins = { -8, -8, -1 }, maxs = { 8, 8, 8 };
	const float dt = 0.05f;
	vec3_t base, vel, cur, dir, angles;
	float t = 0;
	int i;

	VectorCopy( origin, cur );
	cur[2] += DEFAULT_VIEWHEIGHT;
	VectorSubtract( aim, cur, dir );
	vectoangles( dir, angles );
	angles[YAW] += turn;
	AngleVectors( angles, dir, NULL, NULL );
	G_ModifyEyeAngles( cur, angles, qfalse );
	SnapVector( cur );
	dir[2] += 0.1f;
	VectorNormalize( dir );
	VectorScale( dir, 700, vel );
	// backed off from a wall the hand is in
	for ( i = 0; i < 128; i++ ) {
		trace_t tr;
		trap_Trace( &tr, cur, tv( -8, -8, -8 ), maxs, cur, passent, MASK_SOLID );
		if ( !tr.startsolid ) {
			break;
		}
		VectorMA( cur, -0.3f, dir, cur );
	}
	if ( i == 128 ) {
		return qfalse;
	}
	VectorCopy( cur, base );
	for ( i = 0; i < 60; i++ ) {
		vec3_t to;
		trace_t tr;
		float dot;

		t += dt;
		VectorMA( base, t, vel, to );
		to[2] -= 0.5f * 900 * t * t;
		trap_Trace_New( &tr, cur, mins, maxs, to, passent, MASK_SHOT );
		if ( tr.startsolid ) {
			break;
		}
		VectorCopy( tr.endpos, cur );
		if ( tr.fraction >= 1.0f ) {
			continue;
		}
		t += ( tr.fraction - 1 ) * dt;
		vel[2] -= 900 * t;
		dot = DotProduct( vel, tr.plane.normal );
		VectorMA( vel, -2 * dot, tr.plane.normal, vel );
		VectorScale( vel, 0.17f, vel );
		if ( tr.plane.normal[2] > 0.2f && VectorLength( vel ) < 40 ) {
			break;
		}
		VectorAdd( cur, tr.plane.normal, cur );
		VectorCopy( cur, base );
		t = 0;
	}
	VectorCopy( cur, out );
	SnapVector( out );
	return qtrue;
}

// does a stick thrown with this aim blow the door, even when it's a bit off?
static qboolean Rob_StickBlows( const vec3_t origin, const vec3_t aim, int door, int passent, vec3_t rest ) {
	vec3_t at;

	if ( !Rob_StickLands( origin, aim, 3, passent, at ) || !Rob_Blows( at, door ) ) {
		return qfalse;
	}
	if ( !Rob_StickLands( origin, aim, -3, passent, at ) || !Rob_Blows( at, door ) ) {
		return qfalse;
	}
	return Rob_StickLands( origin, aim, 0, passent, rest ) && Rob_Blows( rest, door );
}

/*
As Rob_ThrowSpot, but sure of where the stick ends up: it bounces off walls
and doesn't stay where it's thrown. Returns 2 when it's sure to blow the
door, 1 when it may, and 0 when it won't.
*/
static int Rob_ThrowAim( const vec3_t origin, int door, int passent, vec3_t aim, vec3_t rest, qboolean *jump ) {
	gentity_t *ent = &g_entities[door];
	vec3_t out, at;
	qboolean up;
	int i, may = Rob_ThrowSpot( origin, door, passent, aim, jump );

	VectorCopy( aim, rest );
	if ( may && ( *jump || Rob_StickBlows( origin, aim, door, passent, rest ) ) ) {
		return 2;
	}
	up = origin[2] - 24 > ent->r.absmax[2] + 100 || ent->r.absmin[2] - origin[2] > 200;
	for ( i = 0; i < 25 && !up; i++ ) {
		if ( i == 24 ) {
			VectorAdd( ent->r.absmin, ent->r.absmax, out );
			VectorScale( out, 0.5f, out );
		} else {
			float far = i < 8 ? 40 : i < 16 ? 16 : 90;
			VectorSet( out, origin[0] + cos( i * M_PI / 4 ) * far, origin[1] + sin( i * M_PI / 4 ) * far, origin[2] - 20 );
		}
		if ( Rob_StickBlows( origin, out, door, passent, at ) ) {
			VectorCopy( out, aim );
			VectorCopy( at, rest );
			*jump = qfalse;
			return 2;
		}
	}
	return may;
}

// where the gold can be picked up, and which doors of its safe are in the way
static void Rob_FindGoldGoals( robVault_t *v ) {
	static int list[ROB_MAX_GOALS];
	vec3_t mins, maxs;
	int i, n;

	VectorAdd( v->origin, tv( -51, -51, -35 ), mins );
	VectorAdd( v->origin, tv( 51, 51, 35 ), maxs );
	n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
	v->numGoals = 0;
	for ( i = 0; i < n; i++ ) {
		vec3_t p;
		int blocker;

		Nav_NodeOrigin( list[i], p );
		blocker = Rob_GoldFrom( p, v->origin );
		if ( blocker < 0 ) {
			continue;
		}
		v->blocker[v->numGoals] = blocker;
		v->goals[v->numGoals].node = list[i];
		// well within reach rather than just
		v->goals[v->numGoals++].cost = ( blocker == ENTITYNUM_NONE ? 0 : ROB_COST_BREACH ) +
			(int)( Distance( p, v->origin ) / 4 );
	}
}

static float Rob_Flat( const vec3_t a, const vec3_t b ) {
	return sqrt( Square( a[0] - b[0] ) + Square( a[1] - b[1] ) );
}

static qboolean Rob_NearDoor( const vec3_t p, int door ) {
	gentity_t *ent = &g_entities[door];

	return p[0] > ent->r.absmin[0] - 24 && p[0] < ent->r.absmax[0] + 24 && p[1] > ent->r.absmin[1] - 24 &&
		p[1] < ent->r.absmax[1] + 24 && p[2] > ent->r.absmin[2] - 40 && p[2] < ent->r.absmax[2] + 24;
}

// a place to stop at without sliding off
static qboolean Rob_Steady( const vec3_t p ) {
	int i;

	for ( i = 0; i < 8; i++ ) {
		vec3_t at, down;
		trace_t tr;
		VectorSet( at, p[0] + cos( i * M_PI / 4 ) * 20, p[1] + sin( i * M_PI / 4 ) * 20, p[2] );
		trap_Trace( &tr, p, tv( -14, -14, 0 ), tv( 14, 14, 32 ), at, ENTITYNUM_NONE, MASK_PLAYERSOLID );
		VectorCopy( tr.endpos, at );
		VectorCopy( at, down );
		down[2] -= 24;
		trap_Trace( &tr, at, tv( -14, -14, -23 ), tv( 14, 14, 32 ), down, ENTITYNUM_NONE, MASK_PLAYERSOLID );
		if ( tr.fraction >= 1.0f ) {
			return qfalse;
		}
	}
	return qtrue;
}

// how the other doors around one are that take dynamite, as a stick may fly
// past where they were
static int Rob_DoorStamp( int door ) {
	int i, j, stamp = 17;

	for ( i = 0; i < Nav_NumEnts(); i++ ) {
		gentity_t *ent = &g_entities[Nav_Ent( i )];
		if ( ent->s.number == door || !Rob_IsBreakable( Nav_Ent( i ) ) || ent->s.weapon != WP_DYNAMITE ) {
			continue;
		}
		for ( j = 0; j < 3; j++ ) {
			if ( ent->r.absmin[j] > g_entities[door].r.absmax[j] + 200 || ent->r.absmax[j] < g_entities[door].r.absmin[j] - 200 ) {
				break;
			}
		}
		if ( j == 3 ) {
			stamp = stamp * 31 + ( ent->r.linked && Rob_Intact( Nav_Ent( i ) ) ? i + 1 : 0 );
		}
	}
	return stamp;
}

static void Rob_FindThrows( robDoor_t *d ) {
	static int list[8192];
	vec3_t mins, maxs;
	int i, n, door = d->door;

	d->numGoals = 0;
	VectorAdd( g_entities[door].r.absmin, tv( -130, -130, -130 ), mins );
	VectorAdd( g_entities[door].r.absmax, tv( 130, 130, 130 ), maxs );
	n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
	for ( i = 0; i < n && d->numGoals < ROB_MAX_GOALS; i++ ) {
		vec3_t p, aim, spot;
		qboolean jump;
		int sure;

		Nav_NodeOrigin( list[i], p );
		sure = Rob_ThrowAim( p, door, ENTITYNUM_NONE, aim, spot, &jump );
		if ( !sure ) {
			continue;
		}
		d->goals[d->numGoals].node = list[i];
		// right up against it the stick starts off past it, and from far
		// off it bounces back; without a jump makes for a better throw
		d->goals[d->numGoals++].cost = (int)( fabs( Rob_Flat( p, spot ) - 50 ) * 2 ) + ( jump ? 100 : 0 ) +
			( sure < 2 ? 600 : 0 ) + ( Rob_NearDoor( spot, door ) ? 0 : 300 ) + ( Rob_Steady( p ) ? 0 : 150 );
	}
}

/*
That takes up to half a second for a door, so the ready-made navigation has
it: door, stamp, number of spots and then those, for each way the doors around
it may be
*/
static qboolean Rob_ReadyThrows( robDoor_t *d ) {
	const byte *extra;
	int len = Nav_Extra( &extra ), at = 0, head[3];

	while ( at + (int)sizeof( head ) <= len ) {
		memcpy( head, extra + at, sizeof( head ) );
		at += sizeof( head );
		if ( head[2] < 0 || head[2] > ROB_MAX_GOALS || at + head[2] * (int)sizeof( navGoal_t ) > len ) {
			return qfalse;
		}
		if ( head[0] == d->door && head[1] == d->stamp ) {
			int i;
			memcpy( d->goals, extra + at, head[2] * sizeof( navGoal_t ) );
			d->numGoals = head[2];
			for ( i = 0; i < d->numGoals; i++ ) {
				if ( d->goals[i].node < 0 || d->goals[i].node >= Nav_NumNodes() ) {
					return qfalse;
				}
			}
			return qtrue;
		}
		at += head[2] * sizeof( navGoal_t );
	}
	return qfalse;
}

/*
Where to throw at a door from, kept for the next time the doors around it are
as they are now
*/
static robDoor_t *Rob_Door( int door ) {
	robDoor_t *d = NULL;
	int i, best = 0, stamp = Rob_DoorStamp( door );

	for ( i = 0; i < rob.numDoors && !d; i++ ) {
		if ( rob.doors[i].door == door && rob.doors[i].stamp == stamp ) {
			d = &rob.doors[i];
		} else if ( rob.doors[i].used < rob.doors[best].used ) {
			best = i;
		}
	}
	// none at all: somebody may have stood in the way
	if ( !d || ( !d->numGoals && d->tryTime < level.time ) ) {
		qboolean again = d != NULL;
		if ( !d ) {
			d = &rob.doors[rob.numDoors < ROB_MAX_DOORS ? rob.numDoors++ : best];
		}
		d->door = door;
		d->stamp = stamp;
		d->filled = d->old = qfalse;
		d->tryTime = level.time + 1000;
		if ( again || !Rob_ReadyThrows( d ) ) {
			Rob_FindThrows( d );
		}
	}
	d->used = level.time;
	// when a door elsewhere has changed, the old times will do for a moment
	if ( !d->filled && !( d->old && Nav_Busy() ) ) {
		d->filled = d->old = qtrue;
		Nav_Bias( rob.extra );
		Nav_Fill( d->time, d->goals, d->numGoals, qfalse, NAV_FAR, NAV_FAR );
		Nav_Bias( NULL );
	}
	return d;
}

// a stick thrown from there didn't do it: rather from somewhere else, then
static void Rob_BadThrow( int door, const vec3_t from ) {
	int i, k;

	for ( i = 0; i < rob.numDoors; i++ ) {
		robDoor_t *d = &rob.doors[i];
		if ( d->door != door ) {
			continue;
		}
		for ( k = 0; k < d->numGoals; k++ ) {
			vec3_t p;
			Nav_NodeOrigin( d->goals[k].node, p );
			if ( Distance( p, from ) < 24 ) {
				d->goals[k].cost = MIN( d->goals[k].cost + 200, 5000 );
			}
		}
		d->filled = qfalse;
	}
}

// worth a stick? Some boards can be shot to pieces too, but that takes ages.
static qboolean Rob_TakesDynamite( int door ) {
	return g_entities[door].s.weapon == WP_DYNAMITE || Nav_ShootTime( door ) > ROB_COST_BREACH;
}

/*
The first door on the way from node to a vault's gold that takes dynamite,
ENTITYNUM_NONE when there's none left, -1 when there's no way at all
*/
static int Rob_DoorOnWay( robVault_t *v, int node ) {
	int i, steps;

	if ( v->time[node] >= NAV_FAR ) {
		return -1;
	}
	for ( steps = 0; steps < 4096; steps++ ) {
		const navEdge_t *e = Nav_Next( v->time, node, ROB_COST_BREACH );
		// a goal node may still lead on to a better one
		if ( !e || Nav_EdgeCost( e, ROB_COST_BREACH ) + v->time[e->to] > v->time[node] ) {
			break;
		}
		if ( e->ent && !e->needs && Rob_IsBreakable( Nav_EdgeEntity( e ) ) && Rob_Intact( Nav_EdgeEntity( e ) ) &&
			Rob_TakesDynamite( Nav_EdgeEntity( e ) ) ) {
			return Nav_EdgeEntity( e );
		}
		node = e->to;
	}
	for ( i = 0; i < v->numGoals; i++ ) {
		if ( v->goals[i].node == node ) {
			return v->blocker[i];
		}
	}
	return -1;
}

static qboolean Rob_Ground( const vec3_t p ) {
	vec3_t down;
	trace_t tr;

	VectorCopy( p, down );
	down[2] -= 24;
	trap_Trace( &tr, p, tv( -15, -15, -24 ), tv( 15, 15, 32 ), down, ENTITYNUM_NONE, CONTENTS_SOLID | CONTENTS_PLAYERCLIP );
	return tr.fraction < 1.0f;
}

/*
Does a running jump from p, off the edge there, get a player into the box?
*/
static qboolean Rob_LeapsInto( const vec3_t p, const vec3_t mins, const vec3_t maxs, vec3_t to, int *runUp ) {
	vec3_t at, vel;
	int i, steps;

	for ( i = 0; i < 2; i++ ) {
		to[i] = Com_Clamp( mins[i], maxs[i], p[i] );
	}
	to[2] = p[2];
	VectorSubtract( to, p, vel );
	if ( VectorNormalize( vel ) < 1 ) {
		return qfalse;
	}
	// room for a run up, and then the edge
	VectorCopy( p, at );
	for ( steps = 0; steps < 10; steps++ ) {
		vec3_t next;
		trace_t tr;
		VectorMA( at, 8, vel, next );
		trap_Trace( &tr, at, tv( -15, -15, -6 ), tv( 15, 15, 32 ), next, ENTITYNUM_NONE, CONTENTS_SOLID | CONTENTS_PLAYERCLIP );
		if ( tr.fraction < 1.0f || tr.startsolid ) {
			return qfalse;
		}
		if ( !Rob_Ground( next ) ) {
			break;
		}
		VectorCopy( next, at );
	}
	if ( steps < 6 || steps == 10 ) {
		return qfalse;
	}
	*runUp = steps;
	VectorScale( vel, 110, vel );	// 150 at best
	vel[2] = 270;
	for ( steps = 0; steps < 30; steps++ ) {
		vec3_t next;
		trace_t tr;
		VectorMA( at, 0.05f, vel, next );
		vel[2] -= 900 * 0.05f;
		trap_Trace( &tr, at, tv( -15, -15, -24 ), tv( 15, 15, 32 ), next, ENTITYNUM_NONE, CONTENTS_SOLID | CONTENTS_PLAYERCLIP );
		if ( tr.startsolid ) {
			return qfalse;
		}
		VectorCopy( tr.endpos, at );
		if ( at[0] + 12 > mins[0] && at[0] - 12 < maxs[0] && at[1] + 12 > mins[1] && at[1] - 12 < maxs[1] &&
			at[2] + 30 > mins[2] && at[2] - 22 < maxs[2] ) {
			return qtrue;
		}
		if ( tr.fraction < 1.0f ) {
			return qfalse;
		}
	}
	return qfalse;
}

static void Rob_FindEscapes( void ) {
	static int list[8192];
	int i, j, n, pass, runUp;

	rob.numEscapes = 0;
	// without any to walk into, as from a moving train, those to jump into
	for ( pass = 0; pass < 2 && !rob.numEscapes; pass++ ) {
		for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
			gentity_t *ent = &g_entities[i];
			vec3_t mins, maxs;

			if ( !ent->inuse || !ent->classname || Q_stricmp( ent->classname, "trigger_escape" ) ) {
				continue;
			}
			VectorAdd( ent->r.absmin, tv( -14, -14, -31 ), mins );
			VectorAdd( ent->r.absmax, tv( 14, 14, 23 ), maxs );
			if ( pass ) {
				VectorAdd( mins, tv( -140, -140, -40 ), mins );
				VectorAdd( maxs, tv( 140, 140, 100 ), maxs );
			}
			n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
			for ( j = 0; j < n && rob.numEscapes < ARRAY_LEN( rob.escapes ); j++ ) {
				vec3_t p;
				Nav_NodeOrigin( list[j], p );
				VectorAdd( p, tv( -7, -7, -20 ), mins );
				VectorAdd( p, tv( 7, 7, 28 ), maxs );
				if ( !pass && !trap_EntityContact( mins, maxs, ent ) ) {
					continue;
				}
				if ( pass && !Rob_LeapsInto( p, ent->r.absmin, ent->r.absmax, rob.leapTo[rob.numEscapes], &runUp ) ) {
					continue;
				}
				rob.escapes[rob.numEscapes].node = list[j];
				rob.leap[rob.numEscapes] = pass;
				rob.leapInto[rob.numEscapes] = i;
				rob.escapes[rob.numEscapes].cost = pass ? 2 * (int)Distance( p, rob.leapTo[rob.numEscapes] ) + 60 * ( 10 - runUp ) : 0;
				if ( pass && bot_br_debug.integer ) {
					G_Printf( "ROBLEAP (%.0f %.0f %.0f) run-up %d\n", p[0], p[1], p[2], runUp );
				}
				rob.numEscapes++;
			}
		}
	}
}

// is there a way to the gold from where there's one out?
static qboolean Rob_Reachable( const robVault_t *v ) {
	int i, n = Nav_NumNodes();

	for ( i = 0; i < n; i++ ) {
		if ( v->time[i] < NAV_FAR && v->time[i] > 300 && rob.escapeTime[i] < NAV_FAR ) {
			return qtrue;
		}
	}
	return qfalse;
}

/*
A new round: go for any of the vaults, and another way than the last times as
long as it isn't much further
*/
static void Rob_NewRound( void ) {
	static int list[1024];
	int i, j, n = Nav_NumNodes();

	rob.round = g_roundstarttime;
	rob.vault = rand() % MAX( rob.numVaults, 1 );
	for ( i = 0; i < n; i++ ) {
		rob.bias[i] /= 2;
	}
	for ( i = 0; i < n; i++ ) {
		vec3_t p, mins, maxs;
		int num, extra;

		if ( !rob.used[i] ) {
			continue;
		}
		Nav_NodeOrigin( i, p );
		VectorAdd( p, tv( -80, -80, -40 ), mins );
		VectorAdd( p, tv( 80, 80, 40 ), maxs );
		num = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
		// some stretches more than others, or it'd go back and forth between two
		extra = 1 + ( ( (int)( p[0] + 32768 ) / 512 * 7 + (int)( p[1] + 32768 ) / 512 * 13 + rob.round / 1000 ) % 5 );
		for ( j = 0; j < num; j++ ) {
			rob.bias[list[j]] = MAX( rob.bias[list[j]], extra );
		}
	}
	memset( rob.used, 0, sizeof( rob.used ) );
	rob.stamp = 0;
}

static void Rob_UpdateVault( int i ) {
	robVault_t *v = &rob.vaults[i];

	Nav_Bias( rob.extra );
	Rob_FindGoldGoals( v );
	Nav_Fill( v->time, v->goals, v->numGoals, qfalse, ROB_COST_BREACH, NAV_FAR );
	if ( !Rob_Reachable( v ) ) {
		// only by a way that doesn't lead back, then
		Nav_NoDeadEnds( NULL );
		Nav_Fill( v->time, v->goals, v->numGoals, qfalse, ROB_COST_BREACH, NAV_FAR );
		Nav_NoDeadEnds( rob.escapeTime );
		if ( bot_br_debug.integer ) {
			G_Printf( "ROB vault %d: no way back\n", i + 1 );
		}
	}
	Nav_Bias( NULL );
}

static void Rob_Update( void ) {
	int i, stamp = Nav_EntityStamp();

	if ( rob.round != g_roundstarttime ) {
		Rob_NewRound();
	}
	if ( stamp == rob.stamp ) {
		// the rest of it, one a frame, so as not to hold up the game
		if ( rob.refresh < rob.numVaults && !Nav_Busy() ) {
			Rob_UpdateVault( rob.refresh++ );
		}
		return;
	}
	rob.stamp = stamp;
	for ( i = 0; i < rob.numDoors; i++ ) {
		rob.doors[i].filled = qfalse;
	}
	for ( i = Nav_NumNodes() - 1; i >= 0; i-- ) {
		rob.extra[i] = MIN( rob.bias[i] + rob.trouble[i], 255 );
	}
	Nav_Bias( rob.extra );
	Nav_NoDeadEnds( NULL );
	Nav_Fill( rob.escapeTime, rob.escapes, rob.numEscapes, qfalse, NAV_FAR, NAV_FAR );
	Nav_NoDeadEnds( rob.escapeTime );
	Nav_Bias( NULL );
	rob.refresh = 0;
}

qboolean Rob_Init( void ) {
	int i;

	if ( rob.levelStart == level.startTime + 1 ) {
		if ( rob.valid ) {
			Rob_Update();
		}
		return rob.valid;
	}
	rob.levelStart = level.startTime + 1;
	rob.valid = Nav_Init();
	if ( !rob.valid ) {
		return qfalse;
	}
	rob.numVaults = 0;
	for ( i = MAX_CLIENTS; i < level.num_entities && rob.numVaults < ROB_MAX_VAULTS; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->classname && !Q_stricmp( ent->classname, "item_money" ) &&
			!( ent->flags & FL_DROPPED_ITEM ) ) {
			rob.vaults[rob.numVaults].money = i;
			VectorCopy( ent->r.currentOrigin, rob.vaults[rob.numVaults].origin );
			rob.numVaults++;
		}
	}
	Rob_FindEscapes();
	rob.stamp = 0;
	rob.numDoors = 0;
	memset( rob.used, 0, sizeof( rob.used ) );
	memset( rob.bias, 0, sizeof( rob.bias ) );
	memset( rob.trouble, 0, sizeof( rob.trouble ) );
	Rob_Update();
	while ( rob.refresh < rob.numVaults ) {
		Rob_UpdateVault( rob.refresh++ );
	}
	return qtrue;
}

/*
Writes the ready-made navigation with the throws for every door that takes
dynamite: as they are, with any one of the doors around it gone, and with all
of them gone
*/
static void Rob_Bake( void ) {
	static byte out[1024 * 1024];
	static robDoor_t d;
	int i, j, gone, len = 0, n = Nav_NumEnts();

	for ( i = 0; i < n; i++ ) {
		int stamps[NAV_MAX_ENTS + 2], numStamps = 0;
		d.door = Nav_Ent( i );
		if ( !Rob_IsBreakable( d.door ) || !Rob_TakesDynamite( d.door ) ) {
			continue;
		}
		for ( gone = -2; gone < n; gone++ ) {
			int head[3], k;
			for ( j = 0; j < n; j++ ) {
				gentity_t *ent = &g_entities[Nav_Ent( j )];
				if ( j != i && Rob_IsBreakable( Nav_Ent( j ) ) && ent->s.weapon == WP_DYNAMITE && ( gone == -1 || gone == j ) ) {
					trap_UnlinkEntity( ent );
				}
			}
			d.stamp = Rob_DoorStamp( d.door );
			for ( k = 0; k < numStamps && stamps[k] != d.stamp; k++ ) {
			}
			if ( k == numStamps ) {
				stamps[numStamps++] = d.stamp;
				Rob_FindThrows( &d );
				head[0] = d.door;
				head[1] = d.stamp;
				head[2] = d.numGoals;
				if ( len + sizeof( head ) + d.numGoals * sizeof( navGoal_t ) <= sizeof( out ) ) {
					memcpy( out + len, head, sizeof( head ) );
					len += sizeof( head );
					memcpy( out + len, d.goals, d.numGoals * sizeof( navGoal_t ) );
					len += d.numGoals * sizeof( navGoal_t );
				}
			}
			for ( j = 0; j < n; j++ ) {
				if ( g_entities[Nav_Ent( j )].inuse && Rob_IsBreakable( Nav_Ent( j ) ) ) {
					trap_LinkEntity( &g_entities[Nav_Ent( j )] );
				}
			}
		}
	}
	Nav_Bake( out, len );
}

/*
Has everything ready before the players are in, as it takes a second or so
*/
void Rob_Prepare( void ) {
	int i, k;

	if ( rob.levelStart == level.startTime + 1 || level.time < level.startTime + 200 || !Rob_Init() ) {
		return;
	}
	if ( trap_Cvar_VariableIntegerValue( "bot_navbake" ) ) {
		Rob_Bake();
	}
	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		int node;
		if ( !ent->inuse || !ent->classname || !strstr( ent->classname, "team_CTF" ) ||
			( node = Nav_NodeAt( ent->s.origin, ENTITYNUM_NONE ) ) < 0 ) {
			continue;
		}
		for ( k = 0; k < rob.numVaults; k++ ) {
			int door = Rob_DoorOnWay( &rob.vaults[k], node );
			if ( door >= 0 && door != ENTITYNUM_NONE ) {
				Rob_Door( door );
			}
		}
	}
}

/*
==================
Getting around
==================
*/

#define ROB_EARSHOT	1000.0f	// of the gold: from there on somebody might hear it
#define ROB_CHAIN	24		// nodes to look ahead
#define ROB_PATH	512

typedef struct {
	int			node;			// the last one the bot was at
	int			path[ROB_PATH];	// a way to somewhere that isn't a goal for all
	int			pathLen;
	vec3_t		pathTo;
	float		pathTime;
	navEdge_t	edge;			// a jump, drop or ladder being done
	int			edgeFrom;
	float		edgeUntil;
	vec3_t		stuckPos;
	float		creepTime;		// last went slowly on purpose
	int			shotEnt;		// what it's shooting to pieces
	int			shotHealth;
	float		shotTime;		// since when that's so
	float		freeTime;		// last wasn't stuck inside something
	vec3_t		freePos;
	float		stuckTime;
	vec3_t		onPos;			// where it last got on from
	float		onTime;
	float		dodgeUntil;		// going round something
	vec3_t		dodgeDir;
	int			vault;
	int			vaultRound;
	float		leapUntil;
	int			leap;			// which of the escapes
	int			reachFor;		// the round it got to the gold in, and when
	int			reachTime;
	int			thinkTime;		// the last time it did, and how long after the one before
	int			thinkMsec;
	vec3_t		danger;			// what the path leads away from
	int			chain[ROB_CHAIN];	// where it's about to go
	int			chainLen;
	int			round[ROB_CHAIN * 3];	// a way round something in the way
	int			roundLen;
	float		roundUntil;
	const char	*doing;			// for debugging
	float		saidTime;
	int			rank;			// who has the right of way: lowest
	float		yieldUntil;
	qboolean	fleeing;
	vec3_t		steer;
	int			onHead;			// thinks it's been standing on a player
	float		offUntil;		// getting off that
	vec3_t		offDir;
	vec3_t		aim;			// where to throw the stick
	vec3_t		aimFrom;		// where it was worked out from
	const unsigned short *gainOn;	// the times it's following
	int			gainLeft;		// the least time left by them so far
	float		gainTime;		// since when
	vec3_t		gainPos;		// and where it was then
	float		followTime;		// when it last did
	float		tryTime;		// when to work out a way on again
	int			tryFrom;		// which directions are next then
	vec3_t		tryPos;			// where it did before
	float		swimTime;		// until then it swims for
	int			swimTo;			// this node
	qboolean	quiet;			// walks rather than runs, so as not to be heard
	float		loudUntil;		// has been spotted
	int			health;
} robBot_t;

static robBot_t robBots[MAX_CLIENTS];

// standing still is what it means to do
static void Rob_OnPurpose( bot_state_t *bs ) {
	gentity_t *ent = &g_entities[bs->entitynum];
	trace_t tr;

	robBots[bs->client].stuckTime = robBots[bs->client].onTime = robBots[bs->client].gainTime = FloatTime();
	trap_Trace( &tr, bs->origin, ent->r.mins, ent->r.maxs, bs->origin, bs->client, MASK_PLAYERSOLID | CONTENTS_MOVER );
	if ( !tr.startsolid ) {
		robBots[bs->client].freeTime = FloatTime();
	}
}

static void Rob_LookAlong( bot_state_t *bs, const vec3_t dir ) {
	if ( bs->enemy < 0 ) {
		vectoangles( dir, bs->ideal_viewangles );
	}
}

static void Rob_Face( bot_state_t *bs, const vec3_t dir ) {
	vectoangles( dir, bs->ideal_viewangles );
	VectorCopy( bs->ideal_viewangles, bs->viewangles );
	trap_EA_View( bs->client, bs->viewangles );
}

static qboolean Rob_IsMate( bot_state_t *bs, bot_state_t *other ) {
	return other && other->inuse && other != bs && BotBR_IsRobber( other ) == ( !bs || BotBR_IsRobber( bs ) ) && BotBR_Playing( other );
}

/*
At something in the way until it breaks. From some spots all the shots end up
in the frame; then it's qfalse for a while, to get on to another one.
*/
static qboolean Rob_Shoot( bot_state_t *bs, int entnum ) {
	gentity_t *ent = &g_entities[entnum];

	if ( robBots[bs->client].shotEnt != entnum || robBots[bs->client].shotHealth != ent->health ||
		FloatTime() - robBots[bs->client].shotTime > 9 ) {
		robBots[bs->client].shotEnt = entnum;
		robBots[bs->client].shotHealth = ent->health;
		robBots[bs->client].shotTime = FloatTime();
	}
	return FloatTime() - robBots[bs->client].shotTime < 8 && BotBR_HitBreakable( bs, entnum );
}

/*
Moves a player the way the game would, for working out what comes of it.
up: whether to jump. qfalse when it ends up where it dies.
*/
static qboolean Rob_Predict( bot_state_t *bs, playerState_t *ps, const vec3_t dir, float speed, qboolean up, int msec ) {
	pmove_t pm;
	vec3_t angles;
	int i, until = ps->commandTime + msec;

	memset( &pm, 0, sizeof( pm ) );
	vectoangles( dir, angles );
	pm.ps = ps;
	for ( i = 0; i < 3; i++ ) {
		pm.cmd.angles[i] = ANGLE2SHORT( angles[i] ) - ps->delta_angles[i];
	}
	pm.cmd.forwardmove = speed * 127 / 400;
	pm.cmd.upmove = up ? 127 : 0;
	pm.cmd.weapon = ps->weapon;
	pm.tracemask = MASK_PLAYERSOLID;
	pm.trace = trap_Trace_New;
	pm.pointcontents = trap_PointContents;
	pm.pmove_fixed = pmove_fixed.integer;
	pm.pmove_msec = pmove_msec.integer;
	while ( ps->commandTime < until ) {
		int most = pm.pmove_fixed ? pm.pmove_msec : 66;
		pm.cmd.serverTime = ps->commandTime + MIN( until - ps->commandTime, most );
		Pmove( &pm );
		if ( Nav_Hurts( ps->origin ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

// no floor to stand on near below?
static qboolean Rob_Falls( bot_state_t *bs, const vec3_t at ) {
	vec3_t down;
	trace_t tr;

	VectorCopy( at, down );
	down[2] -= 64;
	trap_Trace( &tr, at, tv( -14, -14, -23 ), tv( 14, 14, 32 ), down, bs->client, MASK_PLAYERSOLID );
	return tr.fraction >= 1.0f || Nav_Hurts( tr.endpos ) ||
		// something that's passing by
		( tr.entityNum < ENTITYNUM_WORLD && g_entities[tr.entityNum].s.pos.trType != TR_STATIONARY );
}

// how long until the bot thinks again: that goes by frames, so a long wait
// follows a short one
static int Rob_ThinkWait( bot_state_t *bs ) {
	return Com_Clamp( 20, 180, 200 - robBots[bs->client].thinkMsec );
}

/*
Moves the bot, no faster than lets it stop before sliding off a ledge
*/
static void Rob_Push( bot_state_t *bs, vec3_t dir, float speed ) {
	static const int speeds[] = { 400, 280, 200, 140, 100, 0 };
	vec3_t ahead, vel;
	int i;

	VectorCopy( bs->cur_ps.velocity, vel );
	vel[2] = 0;
	VectorMA( bs->origin, 0.35f, vel, vel );
	VectorMA( bs->origin, 48, dir, ahead );
	if ( bs->cur_ps.groundEntityNum == ENTITYNUM_NONE || ( !Rob_Falls( bs, vel ) && !Rob_Falls( bs, ahead ) ) ) {
		trap_EA_Move( bs->client, dir, speed );
		return;
	}
	for ( i = -1; i < (int)ARRAY_LEN( speeds ); i++ ) {
		float at = i < 0 ? speed : speeds[i];
		playerState_t ps = bs->cur_ps;
		if ( i >= 0 && at >= speed ) {
			continue;
		}
		if ( Rob_Predict( bs, &ps, dir, at, qfalse, Rob_ThinkWait( bs ) ) && Rob_Predict( bs, &ps, dir, 0, qfalse, 400 ) &&
			!Rob_Falls( bs, ps.origin ) ) {
			if ( i >= 0 ) {
				robBots[bs->client].creepTime = FloatTime();
			}
			trap_EA_Move( bs->client, dir, at );
			return;
		}
	}
	// back then
	robBots[bs->client].creepTime = FloatTime();
	VectorNegate( bs->cur_ps.velocity, dir );
	dir[2] = 0;
	trap_EA_Move( bs->client, dir, VectorNormalize( dir ) > 5 ? 400 : 0 );
}

// to a stop, in a few units; qtrue once it stands still
static qboolean Rob_Stop( bot_state_t *bs ) {
	vec3_t dir;

	VectorNegate( bs->cur_ps.velocity, dir );
	dir[2] = 0;
	if ( VectorNormalize( dir ) > 40 && bs->cur_ps.groundEntityNum != ENTITYNUM_NONE ) {
		trap_EA_Move( bs->client, dir, 400 );
		return qfalse;
	}
	trap_EA_Move( bs->client, vec3_origin, 0 );
	return qtrue;
}

static void Rob_Steer( bot_state_t *bs, const vec3_t to, float speed ) {
	vec3_t dir;

	VectorSubtract( to, bs->origin, dir );
	dir[2] = 0;
	if ( VectorNormalize( dir ) < 1 ) {
		trap_EA_Move( bs->client, dir, 0 );
		return;
	}
	Rob_LookAlong( bs, dir );
	VectorCopy( to, robBots[bs->client].steer );
	if ( robBots[bs->client].edgeUntil > FloatTime() ) {
		trap_EA_Move( bs->client, dir, speed );
		return;
	}
	Rob_Push( bs, dir, speed );
}

// pressed anew each time: holding it does nothing
static void Rob_Jump( bot_state_t *bs ) {
	if ( bs->lastucmd.upmove <= 0 ) {
		trap_EA_Jump( bs->client );
	}
}

static qboolean Rob_TouchesLadder( bot_state_t *bs, const vec3_t dir, float down ) {
	vec3_t a, b;
	trace_t tr;

	VectorCopy( bs->origin, a );
	a[2] -= down;
	VectorMA( a, 2, dir, b );
	VectorMA( a, -4, dir, a );	// a bit into it, at times
	trap_Trace_New( &tr, a, tv( -15, -15, -24 ), tv( 15, 15, 32 ), b, bs->client, MASK_PLAYERSOLID );
	return tr.fraction < 1.0f && ( tr.surfaceFlags & SURF_LADDER );
}

// in the air: hold to what it takes to come down on a spot
static void Rob_Fly( bot_state_t *bs, const vec3_t to ) {
	float vz = bs->cur_ps.velocity[2], h = MAX( bs->origin[2] - to[2], 0 );
	float left = ( vz + sqrt( vz * vz + 2 * 900 * h ) ) / 900;
	vec3_t want;

	VectorSubtract( to, bs->origin, want );
	want[2] = 0;
	VectorScale( want, 1 / MAX( left, 0.1f ), want );
	if ( VectorLength( want ) > 200 ) {
		VectorNormalize( want );
		VectorScale( want, 200, want );
	}
	want[0] -= bs->cur_ps.velocity[0];
	want[1] -= bs->cur_ps.velocity[1];
	trap_EA_Move( bs->client, want, VectorNormalize( want ) > 8 ? 400 : 0 );
}

// on the ground: on at this many units a second and no faster. Friction eats
// all of a slow move, so it takes a push whenever it gets slower than that.
static void Rob_Creep( bot_state_t *bs, const vec3_t to, float speed ) {
	vec3_t dir;
	float now;

	VectorSubtract( to, bs->origin, dir );
	dir[2] = 0;
	VectorNormalize( dir );
	Rob_LookAlong( bs, dir );
	VectorCopy( to, robBots[bs->client].steer );
	robBots[bs->client].creepTime = FloatTime();
	now = sqrt( Square( bs->cur_ps.velocity[0] ) + Square( bs->cur_ps.velocity[1] ) );
	if ( now > speed * 1.3f || ( now > 20 && DotProduct( bs->cur_ps.velocity, dir ) < now * 0.8f ) ) {
		VectorScale( dir, speed, dir );
		dir[0] -= bs->cur_ps.velocity[0];
		dir[1] -= bs->cur_ps.velocity[1];
		VectorNormalize( dir );
		speed = 200;
	} else if ( now < speed ) {
		// what keeps it going at that; or to get it going at all
		speed = FloatTime() - robBots[bs->client].stuckTime > 0.7f && now < 5 ? 165 : MAX( speed, speed * 0.7f + 35 );
	}
	trap_EA_Move( bs->client, dir, speed * 2 );
}

static qboolean Rob_ByDrop( bot_state_t *bs );
static vec_t *Rob_Middle( int entnum );
static robVault_t *Rob_PickVault( bot_state_t *bs );
static gentity_t *Rob_DroppedGold( void );
static void Rob_Trouble( const vec3_t where, int amount );

// would a jump right now get the bot up there?
static qboolean Rob_HopWorks( bot_state_t *bs, const playerState_t *from, const vec3_t dir, int msec, const vec3_t to ) {
	playerState_t ps = *from;
	int i;

	for ( i = 0; i < 20; i++ ) {
		if ( !Rob_Predict( bs, &ps, dir, 400, i == 0, i ? 40 : msec ) ) {
			return qfalse;
		}
		if ( i && ps.groundEntityNum != ENTITYNUM_NONE ) {
			return ps.origin[2] > to[2] - 20 && Rob_Flat( ps.origin, to ) < 64;
		}
	}
	return qfalse;
}

/*
Up a ledge. There's next to no steering in the air, so it takes the right
speed at the right spot: see ahead when that will be, and if it won't be at
all take a few steps back for it.
*/
static void Rob_Hop( bot_state_t *bs, const vec3_t to ) {
	robBot_t *b = &robBots[bs->client];
	vec3_t from, dirs[2], at;
	int i, k, msec = Rob_ThinkWait( bs );

	Nav_NodeOrigin( b->edgeFrom, from );
	VectorSubtract( to, from, dirs[0] );
	VectorSubtract( to, bs->origin, dirs[1] );
	dirs[0][2] = dirs[1][2] = 0;
	VectorNormalize( dirs[0] );
	VectorNormalize( dirs[1] );
	VectorCopy( to, b->steer );
	Rob_LookAlong( bs, dirs[0] );
	for ( i = 0; i < 2; i++ ) {
		if ( Rob_HopWorks( bs, &bs->cur_ps, dirs[i], msec, to ) ) {
			trap_EA_Move( bs->client, dirs[i], 400 );
			Rob_Jump( bs );
			return;
		}
	}
	for ( i = 0; i < 2; i++ ) {
		playerState_t ps = bs->cur_ps;
		for ( k = 0; k < 6; k++ ) {
			if ( !Rob_Predict( bs, &ps, dirs[i], 400, qfalse, k & 1 ? 200 - msec : msec ) || ps.groundEntityNum == ENTITYNUM_NONE ) {
				break;
			}
			if ( Rob_HopWorks( bs, &ps, dirs[i], k & 1 ? msec : 200 - msec, to ) ) {
				trap_EA_Move( bs->client, dirs[i], 400 );
				return;
			}
		}
	}
	if ( FloatTime() - b->stuckTime > 1.2f ) {
		// not from here
		if ( bot_br_debug.integer ) {
			G_Printf( "ROBHOP %d no way up from (%.0f %.0f %.0f) to (%.0f %.0f %.0f)\n", bs->client,
				bs->origin[0], bs->origin[1], bs->origin[2], to[0], to[1], to[2] );
		}
		if ( Rob_ByDrop( bs ) ) {
			Rob_Trouble( bs->origin, 120 );
			b->edgeUntil = 0;
			return;
		}
		Rob_Push( bs, dirs[0], 400 );
		Rob_Jump( bs );
		return;
	}
	VectorMA( to, -100, dirs[0], at );
	VectorSubtract( at, bs->origin, at );
	at[2] = 0;
	VectorNormalize( at );
	Rob_Push( bs, at, 400 );
}

/*
A jump, drop or ladder is seen through once begun; the nodes on the way
don't say much about where the bot is meanwhile. qfalse once it's done.
*/
static qboolean Rob_DoEdge( bot_state_t *bs ) {
	navEdge_t *e = &robBots[bs->client].edge;
	qboolean ground = bs->cur_ps.groundEntityNum != ENTITYNUM_NONE;
	vec3_t to, dir = { 0, 0, 0 }, aim;
	float flat, fall;

	if ( robBots[bs->client].edgeUntil < FloatTime() ) {
		return qfalse;
	}
	Nav_NodeOrigin( e->to, to );
	flat = Rob_Flat( to, bs->origin );
	if ( ground && flat < 20 && fabs( to[2] - bs->origin[2] ) < 20 ) {
		robBots[bs->client].edgeUntil = 0;
		return qfalse;
	}
	dir[e->dir & 1] = e->dir < 2 ? 1 : -1;
	switch ( e->type ) {
	case NAV_JUMP:
		if ( !ground ) {
			// pressing against the ledge is what gets it over it
			vec3_t from;
			Nav_NodeOrigin( robBots[bs->client].edgeFrom, from );
			VectorSubtract( to, from, aim );
			aim[2] = 0;
			VectorNormalize( aim );
			Rob_LookAlong( bs, aim );
			trap_EA_Move( bs->client, aim, 400 );
			return qtrue;
		}
		if ( bs->origin[2] < to[2] - 20 ) {
			if ( flat > 130 ) {
				robBots[bs->client].edgeUntil = 0;
				return qfalse;
			}
			Rob_Hop( bs, to );
			return qtrue;
		}
		Rob_Steer( bs, to, 400 );
		if ( ground ) {
			// over something low, or up already
			vec3_t ahead;
			trace_t tr;
			VectorSubtract( to, bs->origin, ahead );
			ahead[2] = 0;
			VectorNormalize( ahead );
			VectorMA( bs->origin, 12, ahead, ahead );
			trap_Trace( &tr, bs->origin, tv( -15, -15, -2 ), tv( 15, 15, 32 ), ahead, bs->client, MASK_PLAYERSOLID );
			if ( tr.fraction < 1.0f ) {
				Rob_Jump( bs );
			}
		}
		return qtrue;
	case NAV_DROP:
		if ( ground ) {
			if ( bs->origin[2] < to[2] + 20 ) {
				robBots[bs->client].edgeUntil = 0;
				return qfalse;
			}
			// just fast enough to land there, and no faster
			fall = sqrt( 2 * MAX( bs->origin[2] - to[2], 1 ) / 900 );
			Rob_Creep( bs, to, Com_Clamp( 25, 200, flat / MAX( fall, 0.1f ) ) );
			return qtrue;
		}
		if ( fabs( bs->cur_ps.velocity[2] ) < 20 && bs->origin[2] > to[2] + 20 ) {
			// got hold of a ladder on the way: down that, then
			int i;
			for ( i = 0; i < 4; i++ ) {
				VectorSet( aim, 0, 0, 0 );
				aim[i & 1] = i < 2 ? 1 : -1;
				if ( Rob_TouchesLadder( bs, aim, 0 ) || Rob_TouchesLadder( bs, aim, 20 ) ) {
					Rob_Face( bs, aim );
					VectorNegate( aim, aim );
					trap_EA_Move( bs->client, aim, 400 );
					return qtrue;
				}
			}
		}
		Rob_Fly( bs, to );
		return qtrue;
	case NAV_CLIMB:
		if ( ground && flat > 24 && bs->origin[2] > to[2] - 16 && !Rob_TouchesLadder( bs, dir, 0 ) ) {
			// off it already, if not where it meant to
			robBots[bs->client].edgeUntil = 0;
			return qfalse;
		}
		VectorSubtract( to, bs->origin, aim );
		aim[2] = 0;
		VectorNormalize( aim );
		// off to the side or back takes a little more height
		if ( bs->origin[2] < to[2] + ( DotProduct( aim, dir ) > 0.7f ? 2 : 14 ) ) {
			vec3_t start;
			int side = !( e->dir & 1 );

			// straight up from where it starts: there may be a beam or the
			// edge of a hole beside it
			Nav_NodeOrigin( robBots[bs->client].edgeFrom, start );
			Rob_Face( bs, dir );
			VectorScale( dir, 200, aim );
			aim[side] = Com_Clamp( -100, 100, ( start[side] - bs->origin[side] ) * 8 - bs->cur_ps.velocity[side] * 0.5f );
			VectorNormalize( aim );
			trap_EA_Move( bs->client, aim, 400 );
			if ( ground && !Rob_TouchesLadder( bs, dir, 0 ) && FloatTime() - robBots[bs->client].stuckTime > 0.2f ) {
				Rob_Jump( bs );
			}
			return qtrue;
		}
		// sideways it holds on meanwhile
		Rob_Face( bs, fabs( DotProduct( aim, dir ) ) < 0.7f ? dir : aim );
		trap_EA_Move( bs->client, aim, 400 );
		return qtrue;
	case NAV_DESCEND:
		if ( ground && bs->origin[2] < to[2] + 30 ) {
			robBots[bs->client].edgeUntil = 0;
			return qfalse;
		}
		Rob_Face( bs, dir );
		if ( ground ) {
			vec3_t from;
			int axis = e->dir & 1;

			Nav_NodeOrigin( robBots[bs->client].edgeFrom, from );
			if ( fabs( from[!axis] - to[!axis] ) > 8 ) {
				// off to the side of it: to where the ladder's within reach
				// first, and then onto it
				trace_t tr;
				vec3_t at, end;
				VectorSet( at, to[0], to[1], bs->origin[2] );
				VectorMA( at, 20, dir, end );
				trap_Trace_New( &tr, at, tv( -15, -15, -24 ), tv( 15, 15, 32 ), end, bs->client, MASK_PLAYERSOLID );
				if ( tr.fraction < 1.0f && fabs( tr.endpos[axis] - bs->origin[axis] ) > 1.5f ) {
					at[axis] = tr.endpos[axis];
					at[!axis] = from[!axis];
					Rob_Creep( bs, at, 40 );
					Rob_Face( bs, dir );
					return qtrue;
				}
			}
			VectorSubtract( to, bs->origin, aim );
			aim[axis] = 0;
			aim[2] = 0;
			if ( VectorNormalize( aim ) < 1 ) {
				VectorNegate( dir, aim );
			}
			trap_EA_Move( bs->client, aim, 200 );
		} else if ( Rob_TouchesLadder( bs, dir, 0 ) || Rob_TouchesLadder( bs, dir, 20 ) ) {
			// across to where it's clear all the way, then down
			int side = !( e->dir & 1 );
			VectorClear( aim );
			aim[side] = to[side] - bs->origin[side];
			flat = Com_Clamp( 80, 400, fabs( aim[side] ) * 10 );
			if ( fabs( aim[side] ) < 4 ) {
				VectorNegate( dir, aim );
				flat = 400;
			}
			VectorNormalize( aim );
			trap_EA_Move( bs->client, aim, flat );
		} else {
			trap_EA_Move( bs->client, dir, 400 );
		}
		return qtrue;
	}
	return qfalse;
}

static qboolean Rob_RiskyWay( const int *chain, int n, int ahead ) {
	int i;

	for ( i = 0; i < MIN( n, ahead ); i++ ) {
		if ( Nav_Risky( chain[i] ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// the same for what's right by the way
static qboolean Rob_RiskNear( const int *chain, int n ) {
	int i, j;

	for ( i = 0; i < n; i++ ) {
		const navEdge_t *e;
		int num = Nav_Edges( chain[i], &e );
		for ( j = 0; j < num; j++ ) {
			if ( Nav_Risky( e[j].to ) ) {
				return qtrue;
			}
		}
	}
	return Rob_RiskyWay( chain, n, n );
}

// a drop that kills within a jump from here?
static qboolean Rob_ByDrop( bot_state_t *bs ) {
	int i;

	for ( i = 0; i < 8; i++ ) {
		vec3_t at;
		trace_t tr;
		VectorSet( at, bs->origin[0] + cos( i * M_PI / 4 ) * 56, bs->origin[1] + sin( i * M_PI / 4 ) * 56, bs->origin[2] );
		trap_Trace( &tr, bs->origin, tv( -12, -12, 0 ), tv( 12, 12, 32 ), at, bs->client, MASK_PLAYERSOLID );
		if ( tr.fraction < 1.0f ) {
			continue;
		}
		at[2] -= 200;
		trap_Trace( &tr, tr.endpos, tv( -12, -12, -24 ), tv( 12, 12, 32 ), at, bs->client, MASK_PLAYERSOLID );
		if ( tr.fraction >= 1.0f || Nav_Hurts( tr.endpos ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// how far along the way is somebody there? -1 for off it
static float Rob_Along( const vec3_t at, const int *chain, int n ) {
	float best = -1;
	int i;

	for ( i = 0; i < n; i++ ) {
		vec3_t p;
		float d;
		Nav_NodeOrigin( chain[i], p );
		d = Rob_Flat( p, at );
		if ( d < 28 && fabs( p[2] - at[2] ) < 26 ) {
			best = MAX( best, i * 16 - d );
		}
	}
	return best;
}

/*
Tries out which way to go, jumping or not, gets on from a spot where just
walking doesn't; qfalse when none does. It takes a while, so it's two
directions at a time, straight on first.
*/
static qboolean Rob_FindWayOn( bot_state_t *bs, const int *chain, int n ) {
	robBot_t *b = &robBots[bs->client];
	float best = MAX( Rob_Along( bs->origin, chain, n ), 0 ) + 20;
	qboolean found = qfalse, jump = qfalse;
	vec3_t ahead;
	float yaw;
	int i;

	// by a drop that kills it's slow on purpose
	if ( n < 3 || bs->cur_ps.groundEntityNum == ENTITYNUM_NONE || Rob_ByDrop( bs ) ) {
		return qfalse;
	}
	Nav_NodeOrigin( chain[MIN( n - 1, 3 )], ahead );
	yaw = atan2( ahead[1] - bs->origin[1], ahead[0] - bs->origin[0] );
	if ( Distance( bs->origin, b->tryPos ) > 24 ) {
		VectorCopy( bs->origin, b->tryPos );
		b->tryFrom = 0;
	}
	for ( i = b->tryFrom; i < b->tryFrom + 8; i++ ) {
		playerState_t ps = bs->cur_ps;
		float at = yaw + ( ( i >> 2 & 1 ? 1 : -1 ) * ( ( ( i >> 2 ) + 1 ) >> 1 ) ) * M_PI / 4, along;
		int msec = i & 1 ? 600 : 300, k;
		vec3_t dir;

		VectorSet( dir, cos( at ), sin( at ), 0 );
		// it may take one more think to end it
		if ( !Rob_Predict( bs, &ps, dir, 400, i & 2 ? 0 : 1, msec + 60 ) ) {
			continue;
		}
		// then on along the way from there
		for ( k = 0; k < 3; k++ ) {
			along = Rob_Along( ps.origin, chain, n );
			if ( along < 0 ) {
				break;
			}
			Nav_NodeOrigin( chain[MIN( n - 1, (int)( along / 16 ) + 3 )], ahead );
			VectorSubtract( ahead, ps.origin, dir );
			dir[2] = 0;
			VectorNormalize( dir );
			if ( !Rob_Predict( bs, &ps, dir, 400, qfalse, 150 ) ) {
				along = -1;
				break;
			}
		}
		if ( along < 0 || Rob_Falls( bs, ps.origin ) || ps.origin[2] < bs->origin[2] - 50 ) {
			continue;
		}
		along = Rob_Along( ps.origin, chain, n );
		if ( along > best ) {
			best = along;
			found = qtrue;
			jump = !( i & 2 );
			VectorSet( b->dodgeDir, cos( at ), sin( at ), 0 );
			b->dodgeUntil = FloatTime() + msec * 0.001f;
		}
	}
	if ( found ) {
		if ( bot_br_debug.integer ) {
			G_Printf( "ROBWAYON %d (%.0f %.0f %.0f) dir (%.1f %.1f) jump %d for %.1f gets %.0f\n", bs->client, bs->origin[0], bs->origin[1],
				bs->origin[2], b->dodgeDir[0], b->dodgeDir[1], jump, b->dodgeUntil - FloatTime(), best );
		}
		trap_EA_Move( bs->client, b->dodgeDir, 400 );
		if ( jump ) {
			Rob_Jump( bs );
		}
		b->edgeUntil = 0;
		b->stuckTime = b->gainTime = FloatTime();
		b->tryTime = 0;
		b->tryFrom = 0;
	} else {
		b->tryFrom = ( b->tryFrom + 8 ) % 32;
		if ( b->tryFrom ) {
			b->tryTime = 0;		// the rest right away
		}
	}
	return found;
}

/*
Hasn't got anywhere for a while: a step aside and a jump. qtrue while at it.
*/
static qboolean Rob_Unstick( bot_state_t *bs, const vec3_t to, const int *chain, int n ) {
	float stuck;
	qboolean slow;

	if ( robBots[bs->client].dodgeUntil > FloatTime() ) {
		vec3_t dodge;
		VectorCopy( robBots[bs->client].dodgeDir, dodge );
		Rob_Push( bs, dodge, 400 );
		return qtrue;
	}
	if ( Distance( bs->origin, robBots[bs->client].stuckPos ) > 24 ) {
		VectorCopy( bs->origin, robBots[bs->client].stuckPos );
		robBots[bs->client].stuckTime = FloatTime();
	}
	slow = FloatTime() - robBots[bs->client].creepTime < 0.5f;
	// no nearer, or going to and fro
	if ( robBots[bs->client].edgeUntil < FloatTime() && robBots[bs->client].tryTime < FloatTime() &&
		( FloatTime() - robBots[bs->client].stuckTime > ( slow ? 2.0f : 0.5f ) ||
			( robBots[bs->client].followTime == FloatTime() &&
			FloatTime() - robBots[bs->client].gainTime > ( slow ? 4.0f : 1.5f ) ) ) ) {
		robBots[bs->client].tryTime = FloatTime() + 0.4f;
		if ( Rob_FindWayOn( bs, chain, n ) ) {
			return qtrue;
		}
	}
	stuck = FloatTime() - robBots[bs->client].stuckTime;
	if ( stuck > ( robBots[bs->client].edgeUntil > FloatTime() || slow ? 2.0f : 0.7f ) ) {
		vec3_t dir, end;
		trace_t tr;
		float yaw;
		int i;
		qboolean risky = Rob_ByDrop( bs );

		VectorSubtract( to, bs->origin, dir );
		dir[2] = 0;
		VectorNormalize( dir );
		VectorMA( bs->origin, 24, dir, end );
		trap_Trace( &tr, bs->origin, tv( -15, -15, -6 ), tv( 15, 15, 32 ), end, bs->client, MASK_PLAYERSOLID | CONTENTS_MOVER );
		if ( bot_br_debug.integer ) {
			vec3_t at = { 0, 0, 0 };
			if ( robBots[bs->client].node >= 0 ) {
				Nav_NodeOrigin( robBots[bs->client].node, at );
			}
			G_Printf( "ROBSTUCK %d (%.0f %.0f %.0f) node (%.0f %.0f %.0f) to (%.0f %.0f %.0f) edge=%d ent=%d %s state=%d vel=(%.0f %.0f %.0f) ground=%d\n", bs->client,
				bs->origin[0], bs->origin[1], bs->origin[2], at[0], at[1], at[2], to[0], to[1], to[2],
				robBots[bs->client].edgeUntil > FloatTime() ? robBots[bs->client].edge.type : -1, tr.fraction < 1 || tr.startsolid ? tr.entityNum : -1,
				tr.fraction < 1 && tr.entityNum < ENTITYNUM_WORLD && g_entities[tr.entityNum].classname ? g_entities[tr.entityNum].classname : "-",
				bs->br_state, bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], bs->cur_ps.velocity[2], bs->cur_ps.groundEntityNum );
		}
		// back from a door, to let it swing; round anything else
		yaw = atan2( dir[1], dir[0] );
		if ( tr.fraction < 1.0f && tr.entityNum < ENTITYNUM_WORLD && g_entities[tr.entityNum].s.eType == ET_MOVER ) {
			yaw += M_PI + crandom() * 0.5f;
		} else {
			yaw += ( random() < 0.5f ? 1 : -1 ) * ( 0.6f + random() * 1.4f );
			if ( !risky ) {
				Rob_Jump( bs );
			}
		}
		// but not off a ledge
		for ( i = 0; i < 12; i++ ) {
			VectorSet( robBots[bs->client].dodgeDir, cos( yaw ), sin( yaw ), 0 );
			VectorMA( bs->origin, risky ? 32 : 56, robBots[bs->client].dodgeDir, end );
			if ( Nav_Straight( bs->origin, end, bs->client ) ) {
				break;
			}
			yaw += 2.4f;
		}
		if ( i == 12 ) {
			// no room, as between double doors: back a bit
			VectorScale( dir, robBots[bs->client].node >= 0 && !Nav_Risky( robBots[bs->client].node ) ? -1 : 0,
				robBots[bs->client].dodgeDir );
		}
		robBots[bs->client].dodgeUntil = FloatTime() + ( risky ? 0.1f : 0.25f ) + random() * ( risky ? 0.1f : 0.3f );
		robBots[bs->client].edgeUntil = 0;
		robBots[bs->client].stuckTime = FloatTime();
		robBots[bs->client].pathLen = 0;
		if ( robBots[bs->client].yieldUntil > FloatTime() ) {
			robBots[bs->client].roundUntil = 0;
		}
		return qtrue;
	}
	return qfalse;
}

/*
Is there a mate with the right of way just ahead? Then stay back, so that it
can turn round.
*/
static qboolean Rob_KeepDistance( bot_state_t *bs, const int *chain, int n ) {
	extern bot_state_t *botstates[MAX_CLIENTS];
	int i, k;

	for ( i = 0; i < level.maxclients; i++ ) {
		bot_state_t *other = botstates[i];
		if ( !Rob_IsMate( bs, other ) || robBots[i].rank > robBots[bs->client].rank ||
			Distance( other->origin, bs->origin ) > 110 ) {
			continue;
		}
		for ( k = 0; k < MIN( n, 8 ); k++ ) {
			vec3_t p;
			Nav_NodeOrigin( chain[k], p );
			if ( Rob_Flat( p, other->origin ) < 34 && fabs( p[2] - other->origin[2] ) < 60 &&
				( k > 1 || Rob_Flat( p, other->origin ) < Rob_Flat( bs->origin, other->origin ) ) ) {
				return qtrue;
			}
		}
	}
	return qfalse;
}

static unsigned short rob_from[NAV_MAX_NODES];
static int rob_list[1024];

/*
Find a way round an entity the bot bumped into, back onto its chain of nodes
*/
static qboolean Rob_GoRound( bot_state_t *bs, const int *chain, int n, int entnum ) {
	navGoal_t from;
	int i, pass, best = -1;

	from.node = robBots[bs->client].node;
	from.cost = 0;
	if ( from.node < 0 ) {
		return qfalse;
	}
	// with room for cutting a corner, if there's that much
	for ( pass = 0; pass < 2 && best < 0; pass++ ) {
		int bestTime = 600, along = 0;
		if ( entnum < MAX_CLIENTS ) {
			Nav_Avoid( g_entities[entnum].r.currentOrigin, pass ? 30 : 38 );
		} else {
			Nav_AvoidEntity( entnum, pass ? 17 : 24 );
		}
		Nav_Fill( rob_from, &from, 1, qtrue, NAV_FAR, 600 );
		// back on where it gets the bot furthest for the time it takes
		for ( i = 1; i < n; i++ ) {
			const navEdge_t *e = Nav_EdgeBetween( chain[i - 1], chain[i] );
			along += e ? e->cost : 0;
			if ( rob_from[chain[i]] < NAV_FAR && !Nav_Avoided( chain[i] ) && rob_from[chain[i]] - along < bestTime &&
				along > 15 ) {
				bestTime = rob_from[chain[i]] - along;
				best = i;
			}
		}
		Nav_Avoid( NULL, 0 );
	}
	if ( best < 0 ) {
		return qfalse;
	}
	n = Nav_PathTo( rob_from, chain[best], NAV_FAR, robBots[bs->client].round, ARRAY_LEN( robBots[0].round ) );
	if ( n < 2 ) {
		return qfalse;
	}
	robBots[bs->client].roundLen = n;
	robBots[bs->client].roundUntil = FloatTime() + 1.0f + rob_from[chain[best]] * 0.015f;
	return qtrue;
}

// where to go to open a door that only a trigger opens
static qboolean Rob_DoorTrigger( bot_state_t *bs, int door, vec3_t to ) {
	int i, k;

	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->target || !ent->r.linked || !( ent->r.contents & CONTENTS_TRIGGER ) ||
			Q_stricmp( ent->target, g_entities[door].targetname ) ) {
			continue;
		}
		for ( k = 0; k < 3; k++ ) {
			to[k] = Com_Clamp( ent->r.absmin[k] + 1, ent->r.absmax[k] - 1, bs->origin[k] );
		}
		if ( Distance( to, bs->origin ) < 150 ) {
			return qtrue;
		}
	}
	return qfalse;
}

// is there burning dynamite that p isn't safe from?
static qboolean Rob_Burning( vec3_t p ) {
	int i;

	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->s.eType == ET_MISSILE && ent->s.weapon == WP_DYNAMITE && ent->think &&
			ent->nextthink > level.time && Distance( ent->r.currentOrigin, p ) < 400 &&
			!BotBR_SafeFrom( ent->r.currentOrigin, p, i ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

/*
A trapdoor on the way down: open it from the side, as it won't with somebody
on it, and wait for it to be up
*/
static qboolean Rob_OpenHatch( bot_state_t *bs, const int *chain, int n ) {
	int k, hatch = ENTITYNUM_NONE, best = -1;
	gentity_t *ent;
	vec3_t p, mins, maxs;
	float bestDist = 1e9f;

	for ( k = 0; k < MIN( n, 6 ); k++ ) {
		Nav_NodeOrigin( chain[k], p );
		if ( ( hatch = Nav_HatchAt( p ) ) != ENTITYNUM_NONE ) {
			break;
		}
	}
	if ( hatch == ENTITYNUM_NONE ) {
		return qfalse;
	}
	ent = &g_entities[hatch];
	Nav_NodeOrigin( chain[n - 1], p );
	if ( bs->origin[2] < ent->r.absmin[2] || p[2] > bs->origin[2] + 8 ||
		( ent->moverState == MOVER_POS2 && ( bs->cur_ps.groundEntityNum != hatch ) && ( ent->nextthink <= level.time || ent->nextthink > level.time + 1200 ) ) ) {
		return qfalse;
	}
	// over the floor right beside it
	VectorAdd( bs->origin, tv( -120, -120, -40 ), mins );
	VectorAdd( bs->origin, tv( 120, 120, 40 ), maxs );
	n = Nav_NodesInBox( mins, maxs, rob_list, ARRAY_LEN( rob_list ) );
	for ( k = 0; k < n; k++ ) {
		const navEdge_t *e;
		int j, num = Nav_Edges( rob_list[k], &e );
		qboolean beside = qfalse;

		Nav_NodeOrigin( rob_list[k], p );
		if ( Nav_HatchAt( p ) != ENTITYNUM_NONE || p[2] > bs->origin[2] + 22 || Distance( p, bs->origin ) >= bestDist ) {
			continue;
		}
		for ( j = 0; j < num && !beside; j++ ) {
			vec3_t q;
			Nav_NodeOrigin( e[j].to, q );
			beside = Nav_HatchAt( q ) == hatch && fabs( p[2] - 24 - ( ent->r.absmin[2] + ent->r.absmax[2] ) / 2 ) < 24;
		}
		if ( beside && ( Distance( p, bs->origin ) < 24 || Nav_HatchAt( bs->origin ) == hatch ||
			Nav_Straight( bs->origin, p, bs->client ) ) ) {
			bestDist = Distance( p, bs->origin );
			best = rob_list[k];
		}
	}
	if ( best < 0 ) {
		return qfalse;
	}
	Nav_NodeOrigin( best, p );
	if ( Nav_HatchAt( bs->origin ) == hatch || Rob_Flat( p, bs->origin ) > 20 ) {
		Rob_Steer( bs, p, 400 );
	} else if ( ent->moverState == MOVER_POS1 ) {
		// up against it
		for ( k = 0; k < 2; k++ ) {
			p[k] = Com_Clamp( ent->r.absmin[k], ent->r.absmax[k], bs->origin[k] );
		}
		Rob_Steer( bs, p, 160 );
	} else {
		trap_EA_Move( bs->client, vec3_origin, 0 );
		Rob_OnPurpose( bs );
	}
	return qtrue;
}

// going down so steeply that a player at full speed leaves the ground?
static qboolean Rob_SteepWay( const int *chain, int n ) {
	int i;
	vec3_t a, b;

	for ( i = 0; i < MIN( n, 5 ) - 1; i++ ) {
		Nav_NodeOrigin( chain[i], a );
		Nav_NodeOrigin( chain[i + 1], b );
		if ( b[2] < a[2] - 10 ) {
			return qtrue;
		}
	}
	return qfalse;
}

// along the nodes of chain, from where the bot is
static void Rob_Walk( bot_state_t *bs, const int *chain, int n ) {
	vec3_t to, ahead;
	trace_t tr;
	int i, k;

	if ( robBots[bs->client].roundUntil > FloatTime() && robBots[bs->client].edgeUntil < FloatTime() ) {
		const int *round = robBots[bs->client].round;
		int len = robBots[bs->client].roundLen;
		int at = -1;
		float d, bestDist = 48;
		// wherever on it the bot is by now, a little off it or not
		for ( i = 0; i < len; i++ ) {
			Nav_NodeOrigin( round[i], to );
			d = Rob_Flat( to, bs->origin );
			if ( fabs( to[2] - bs->origin[2] ) < 48 && d <= bestDist ) {
				bestDist = d;
				at = i;
			}
		}
		i = at;
		if ( i < 0 || i >= len - 1 ) {
			robBots[bs->client].roundUntil = 0;
		} else {
			chain = round + i;
			n = MIN( len - i, ROB_CHAIN );
		}
	}
	memcpy( robBots[bs->client].chain, chain, n * sizeof( *chain ) );
	robBots[bs->client].chainLen = n;
	if ( robBots[bs->client].edgeUntil < FloatTime() && !robBots[bs->client].fleeing &&
		robBots[bs->client].yieldUntil < FloatTime() && Rob_KeepDistance( bs, chain, n ) ) {
		trap_EA_Move( bs->client, vec3_origin, 0 );
		Rob_OnPurpose( bs );
		return;
	}
	if ( !robBots[bs->client].fleeing ) {
		Nav_NodeOrigin( chain[MIN( n - 1, 3 )], to );
		if ( Rob_Burning( to ) && !Rob_Burning( bs->origin ) ) {
			trap_EA_Move( bs->client, vec3_origin, 0 );
			Rob_OnPurpose( bs );
			return;
		}
	}
	Nav_NodeOrigin( chain[MIN( n - 1, 1 )], to );
	if ( Rob_Unstick( bs, to, chain, n ) ) {
		return;
	}
	if ( robBots[bs->client].edgeUntil > FloatTime() && Rob_DoEdge( bs ) ) {
		return;
	}
	if ( Rob_OpenHatch( bs, chain, n ) ) {
		return;
	}
	// as far as it's walking
	for ( k = 0; k < n - 1; k++ ) {
		const navEdge_t *e = Nav_EdgeBetween( chain[k], chain[k + 1] );
		if ( !e || e->type != NAV_WALK ) {
			break;
		}
		if ( k < 5 && e->ent && !e->needs && Rob_IsBreakable( Nav_EdgeEntity( e ) ) && Rob_Intact( Nav_EdgeEntity( e ) ) ) {
			if ( Rob_Shoot( bs, Nav_EdgeEntity( e ) ) ) {
				Rob_OnPurpose( bs );
				return;
			}
		}
	}
	Nav_NodeOrigin( chain[k], to );
	if ( k < n - 1 ) {
		const navEdge_t *e = Nav_EdgeBetween( chain[k], chain[k + 1] );
		if ( e && e->ent && !e->needs && Rob_IsBreakable( Nav_EdgeEntity( e ) ) && Rob_Intact( Nav_EdgeEntity( e ) ) && k < 5 &&
			Rob_Shoot( bs, Nav_EdgeEntity( e ) ) ) {
			Rob_OnPurpose( bs );
			return;
		}
		if ( e && Rob_Flat( to, bs->origin ) < ( e->type == NAV_CLIMB ? 5 : 14 ) && fabs( to[2] - bs->origin[2] ) < 24 ) {
			robBots[bs->client].edge = *e;
			robBots[bs->client].edgeFrom = chain[k];
			robBots[bs->client].edgeUntil = FloatTime() + 1.5f + MIN( e->cost * 0.02f, 6 );
			Rob_DoEdge( bs );
			return;
		}
	}
	// there's no steering in the air, and a player going down steeply at
	// any speed leaves the ground at every step
	if ( Rob_SteepWay( chain, n ) && Rob_RiskNear( chain, n ) ) {
		Nav_NodeOrigin( chain[MIN( k, 1 )], to );
		Rob_Creep( bs, to, 50 );
		return;
	}
	// slowly up to a deep drop, as it takes some aim
	if ( k < n - 1 && Rob_Flat( to, bs->origin ) < 70 ) {
		vec3_t down;
		const navEdge_t *e = Nav_EdgeBetween( chain[k], chain[k + 1] );
		Nav_NodeOrigin( chain[k + 1], down );
		if ( e && e->type == NAV_DROP && to[2] - down[2] > 60 && Nav_Straight( bs->origin, to, bs->client ) ) {
			Rob_Creep( bs, to, 40 + Rob_Flat( to, bs->origin ) * 2 );
			return;
		}
	}
	// straight to the furthest of them there's a straight way to
	for ( i = k; i > 1; i-- ) {
		Nav_NodeOrigin( chain[i], to );
		if ( Nav_Straight( bs->origin, to, bs->client ) ) {
			break;
		}
	}
	if ( i <= 1 ) {
		Nav_NodeOrigin( chain[MIN( k, 1 )], to );
		if ( k >= 1 && !Nav_Straight( bs->origin, to, bs->client ) ) {
			vec3_t first;
			Nav_NodeOrigin( chain[0], first );
			if ( Rob_Flat( first, bs->origin ) > 5 ) {
				VectorCopy( first, to );
			}
		}
	}
	// something in the way after all
	if ( FloatTime() - robBots[bs->client].stuckTime > 0.25f ) {
		VectorSubtract( to, bs->origin, ahead );
		ahead[2] = 0;
		VectorNormalize( ahead );
		VectorMA( bs->origin, 32, ahead, ahead );
		trap_Trace( &tr, bs->origin, tv( -15, -15, -6 ), tv( 15, 15, 32 ), ahead, bs->client, MASK_PLAYERSOLID | CONTENTS_MOVER );
		if ( tr.startsolid ) {
			// a door that swung into the bot
			trap_Trace( &tr, bs->origin, tv( -15, -15, -6 ), tv( 15, 15, 32 ), bs->origin, bs->client, MASK_PLAYERSOLID | CONTENTS_MOVER );
		}
		if ( ( tr.fraction < 1.0f || tr.startsolid ) && tr.entityNum == ENTITYNUM_WORLD ) {
			// a corner: along one side of it, then the other
			int first = (int)( FloatTime() * 2.5f ) & 1;
			if ( fabs( to[first] - bs->origin[first] ) < 1 ) {
				first = !first;
			}
			to[!first] = bs->origin[!first];
		}
		if ( ( tr.fraction < 1.0f || tr.startsolid ) && tr.entityNum < ENTITYNUM_WORLD ) {
			gentity_t *ent = &g_entities[tr.entityNum];
			if ( Rob_IsBreakable( tr.entityNum ) ) {
				if ( Rob_Intact( tr.entityNum ) && Rob_Shoot( bs, tr.entityNum ) ) {
					robBots[bs->client].stuckTime = FloatTime() - 0.3f;
					return;
				}
			} else if ( ent->s.eType == ET_MOVER && ent->moverState == MOVER_POS1 && ent->targetname ) {
				if ( Rob_DoorTrigger( bs, tr.entityNum, to ) ) {
					Rob_Steer( bs, to, 400 );
					return;
				}
			} else if ( ent->s.eType != ET_MOVER || ent->moverState == MOVER_POS2 ||
				FloatTime() - robBots[bs->client].stuckTime > 0.5f ) {
				if ( robBots[bs->client].roundUntil < FloatTime() && Rob_GoRound( bs, chain, n, tr.entityNum ) ) {
					return;
				}
			}
		}
	}
	if ( robBots[bs->client].quiet && bs->cur_ps.groundEntityNum != ENTITYNUM_NONE &&
		( k >= 4 || k == n - 1 ) && FloatTime() - robBots[bs->client].stuckTime < 0.5f ) {
		robBots[bs->client].creepTime = FloatTime();
		trap_EA_Action( bs->client, ACTION_WALK );
		Rob_Steer( bs, to, 200 );
		return;
	}
	Rob_Steer( bs, to, ( k == n - 1 && i == k && Rob_Flat( to, bs->origin ) < 24 ) ||
		Rob_RiskyWay( chain, n, 4 ) ? 200 : 400 );
}

/*
Should it walk, for nobody to hear it? Only bots that think of it, and not
once an enemy knows where it is.
*/
static qboolean Rob_Sneaks( bot_state_t *bs ) {
	robBot_t *b = &robBots[bs->client];
	float sharp = Com_Clamp( 0, 1, ( bs->settings.skill - 1 ) / 3 );
	int health = bs->cur_ps.stats[STAT_HEALTH];

	if ( bs->enemy >= 0 || health < b->health ) {
		b->loudUntil = FloatTime() + 8;
	}
	b->health = health;
	return b->loudUntil < FloatTime() && ( ( bs->br_planSeed >> 8 ) & 255 ) < 256 * ( 0.25f + 0.75f * sharp );
}

void Rob_Quiet( bot_state_t *bs, qboolean quiet ) {
	robBots[bs->client].quiet = Rob_Sneaks( bs ) && quiet;
}

/*
Robbers run until somebody by the bank might hear them. There's no point in
walking once it's been blown open, or when one of them has been spotted, and
no time for it late in the round.
*/
static qboolean Rob_ShouldSneak( bot_state_t *bs ) {
	extern bot_state_t *botstates[MAX_CLIENTS];
	robVault_t *v = Rob_PickVault( bs );
	int i;

	if ( !v || bs->cur_ps.powerups[PW_GOLD] || BotBR_GoldCarrier() >= 0 || Rob_DroppedGold() ||
		BotBR_VaultIsOpen( v->money ) || level.time - g_roundstarttime > g_roundtime.value * 60000 * 0.6f ) {
		return qfalse;
	}
	for ( i = 0; i < level.maxclients; i++ ) {
		if ( !Rob_IsMate( NULL, botstates[i] ) ) {
			continue;
		}
		if ( botstates[i]->br_state == BRS_THROWN ) {
			rob.blast = g_roundstarttime;
		}
		if ( i != bs->client && robBots[i].loudUntil > FloatTime() &&
			Distance( botstates[i]->origin, bs->origin ) < 800 ) {
			return qfalse;
		}
	}
	return rob.blast != g_roundstarttime && ( Distance( bs->origin, v->origin ) < ROB_EARSHOT || bs->heard_until > FloatTime() - 3 );
}

// standing on a spot that leads nowhere, like the edge of an open safe: the
// nearest one that does
static int Rob_LiveNode( bot_state_t *bs, const unsigned short *time ) {
	vec3_t mins, maxs, p;
	float best = 1e9f;
	int i, num, node = -1;

	VectorAdd( bs->origin, tv( -48, -48, -64 ), mins );
	VectorAdd( bs->origin, tv( 48, 48, 24 ), maxs );
	num = Nav_NodesInBox( mins, maxs, rob_list, ARRAY_LEN( rob_list ) );
	for ( i = 0; i < num; i++ ) {
		Nav_NodeOrigin( rob_list[i], p );
		if ( time[rob_list[i]] < NAV_FAR && Distance( p, bs->origin ) < best ) {
			best = Distance( p, bs->origin );
			node = rob_list[i];
		}
	}
	return node;
}

// fell into deep water: over to a good spot to get out at
static qboolean Rob_Swim( bot_state_t *bs, const unsigned short *time ) {
	robBot_t *b = &robBots[bs->client];
	vec3_t mins, maxs, p;
	trace_t tr;
	int i, num;

	if ( g_entities[bs->entitynum].waterlevel >= 2 ) {
		// can it stand there?
		VectorCopy( bs->origin, p );
		p[2] -= 48;
		trap_Trace( &tr, bs->origin, tv( -15, -15, -24 ), tv( 15, 15, 32 ), p, bs->client, MASK_PLAYERSOLID );
	}
	if ( g_entities[bs->entitynum].waterlevel < 2 || ( tr.fraction < 1.0f && !Nav_Deep( tr.endpos ) ) ) {
		b->swimTime = 0;
		return qfalse;
	}
	if ( b->swimTime < FloatTime() ) {
		float best = 1e9f;
		b->swimTo = -1;
		VectorAdd( bs->origin, tv( -400, -400, -150 ), mins );
		VectorAdd( bs->origin, tv( 400, 400, 100 ), maxs );
		num = Nav_NodesInBox( mins, maxs, rob_list, ARRAY_LEN( rob_list ) );
		for ( i = 0; i < num; i++ ) {
			// another one each time
			float cost = time[rob_list[i]] * ( 0.5f + random() ) ;
			if ( time[rob_list[i]] >= NAV_FAR ) {
				continue;
			}
			Nav_NodeOrigin( rob_list[i], p );
			cost += Distance( p, bs->origin ) * 2;
			if ( cost >= best ) {
				continue;
			}
			trap_Trace( &tr, bs->origin, tv( -15, -15, 0 ), tv( 15, 15, 16 ), p, bs->client, MASK_PLAYERSOLID );
			if ( tr.fraction < 1.0f ) {
				continue;
			}
			best = cost;
			b->swimTo = rob_list[i];
		}
		b->swimTime = FloatTime() + 3;
		if ( bot_br_debug.integer ) {
			G_Printf( "ROBSWIM %d (%.0f %.0f %.0f) to %d\n", bs->client, bs->origin[0], bs->origin[1], bs->origin[2], b->swimTo );
		}
	}
	if ( b->swimTo < 0 ) {
		return qfalse;
	}
	Nav_NodeOrigin( b->swimTo, p );
	VectorSubtract( p, bs->origin, p );
	p[2] = 0;
	VectorNormalize( p );
	Rob_LookAlong( bs, p );
	trap_EA_Move( bs->client, p, 400 );
	trap_EA_Jump( bs->client );
	b->edgeUntil = 0;
	return qtrue;
}

// on towards the goals times are for; qfalse at the end, or without a way
static qboolean Rob_Follow( bot_state_t *bs, const unsigned short *time ) {
	int chain[ROB_CHAIN], n = 1, node = robBots[bs->client].node;

	if ( Rob_Swim( bs, time ) ) {
		return qtrue;
	}
	if ( node >= 0 && time[node] >= NAV_FAR ) {
		node = robBots[bs->client].node = Rob_LiveNode( bs, time );
	}
	if ( node < 0 || time[node] >= NAV_FAR ) {
		return qfalse;
	}
	if ( time != robBots[bs->client].gainOn || time[node] < robBots[bs->client].gainLeft - 10 ||
		time[node] > robBots[bs->client].gainLeft + 150 || FloatTime() - robBots[bs->client].followTime > 0.3f ||
		Distance( bs->origin, robBots[bs->client].gainPos ) > 100 ) {
		VectorCopy( bs->origin, robBots[bs->client].gainPos );
		robBots[bs->client].gainOn = time;
		robBots[bs->client].gainLeft = time[node];
		robBots[bs->client].gainTime = FloatTime();
	}
	robBots[bs->client].followTime = FloatTime();
	chain[0] = node;
	while ( n < ROB_CHAIN ) {
		const navEdge_t *e = Nav_Next( time, chain[n - 1], ROB_COST_BREACH );
		if ( !e || Nav_EdgeCost( e, ROB_COST_BREACH ) + time[e->to] > time[chain[n - 1]] ||
			( e->ent && Nav_EdgeCost( e, NAV_FAR ) >= NAV_FAR ) ) {
			break;
		}
		chain[n++] = e->to;
	}
	if ( n == 1 && robBots[bs->client].edgeUntil < FloatTime() ) {
		vec3_t at;
		Nav_NodeOrigin( node, at );
		if ( Rob_Flat( at, bs->origin ) < 8 ) {
			return qfalse;
		}
	}
	Rob_Walk( bs, chain, n );
	return qtrue;
}

// along the bot's own path; qfalse at its end, or when it's lost it
static qboolean Rob_FollowPath( bot_state_t *bs ) {
	int i, best = -1, len = robBots[bs->client].pathLen;
	const int *path = robBots[bs->client].path;
	float bestDist = 48;

	for ( i = 0; i < len; i++ ) {
		vec3_t p;
		float d;
		if ( path[i] == robBots[bs->client].node ) {
			best = i;
			break;
		}
		Nav_NodeOrigin( path[i], p );
		d = Distance( p, bs->origin );
		if ( d < bestDist ) {
			bestDist = d;
			best = i;
		}
	}
	if ( robBots[bs->client].edgeUntil < FloatTime() ) {
		if ( best < 0 ) {
			robBots[bs->client].pathLen = 0;
			return qfalse;
		}
		if ( best == len - 1 ) {
			vec3_t p;
			Nav_NodeOrigin( path[best], p );
			if ( Rob_Flat( p, bs->origin ) < 12 ) {
				return qfalse;
			}
		}
	}
	best = MAX( best, 0 );
	Rob_Walk( bs, path + best, MIN( len - best, ROB_CHAIN ) );
	return qtrue;
}

/*
In the way of a mate with the right of way? Then off to the nearest spot
that isn't on its way, without going past it.
*/
static qboolean Rob_Yield( bot_state_t *bs ) {
	extern bot_state_t *botstates[MAX_CLIENTS];
	int i, j, k, t, n = Nav_NumNodes();
	navGoal_t from;

	if ( robBots[bs->client].yieldUntil > FloatTime() && robBots[bs->client].pathLen ) {
		if ( !Rob_FollowPath( bs ) ) {
			trap_EA_Move( bs->client, vec3_origin, 0 );
			Rob_OnPurpose( bs );
		}
		return qtrue;
	}
	for ( i = 0; i < level.maxclients; i++ ) {
		bot_state_t *other = botstates[i];
		const int *chain = robBots[i].chain;
		int len = robBots[i].chainLen;
		vec3_t p;

		if ( !Rob_IsMate( bs, other ) || robBots[i].rank > robBots[bs->client].rank ||
			Distance( other->origin, bs->origin ) > 200 || robBots[bs->client].node < 0 ) {
			continue;
		}
		for ( k = 0; k < MIN( len, 14 ); k++ ) {
			Nav_NodeOrigin( chain[k], p );
			if ( Rob_Flat( p, bs->origin ) < 34 && fabs( p[2] - bs->origin[2] ) < 60 ) {
				break;
			}
		}
		if ( k >= MIN( len, 14 ) ) {
			continue;
		}
		from.node = robBots[bs->client].node;
		from.cost = 0;
		Nav_Avoid( other->origin, 36 );
		Nav_Fill( rob_from, &from, 1, qtrue, NAV_FAR, 400 );
		Nav_Avoid( NULL, 0 );
		for ( t = 0; t <= 400; t += 10 ) {
			for ( j = 0; j < n; j++ ) {
				if ( rob_from[j] < t || rob_from[j] >= t + 10 ) {
					continue;
				}
				Nav_NodeOrigin( j, p );
				if ( Rob_Flat( p, other->origin ) < 50 && fabs( p[2] - other->origin[2] ) < 60 ) {
					continue;
				}
				for ( k = 0; k < len; k++ ) {
					vec3_t q;
					Nav_NodeOrigin( chain[k], q );
					if ( Rob_Flat( p, q ) < 46 && fabs( p[2] - q[2] ) < 60 ) {
						break;
					}
				}
				if ( k < len ) {
					continue;
				}
				robBots[bs->client].pathLen = Nav_PathTo( rob_from, j, NAV_FAR, robBots[bs->client].path, ROB_PATH );
				VectorCopy( p, robBots[bs->client].pathTo );
				robBots[bs->client].pathTime = 0;
				robBots[bs->client].yieldUntil = FloatTime() + 1.0f;
				if ( !Rob_FollowPath( bs ) ) {
					trap_EA_Move( bs->client, vec3_origin, 0 );
				}
				return qtrue;
			}
		}
	}
	return qfalse;
}

// nobody gets past a bot that waits on a trapdoor or right beside it, and the
// door won't open either
static qboolean Rob_OffHatch( bot_state_t *bs ) {
	int hatch = Nav_HatchAt( bs->origin ), i, best = -1, n = Nav_NumNodes();
	navGoal_t from;
	vec3_t p, mid;

	if ( hatch == ENTITYNUM_NONE || robBots[bs->client].node < 0 || bs->cur_ps.groundEntityNum == ENTITYNUM_NONE ) {
		return qfalse;
	}
	VectorCopy( Rob_Middle( hatch ), mid );
	from.node = robBots[bs->client].node;
	from.cost = 0;
	Nav_Fill( rob_from, &from, 1, qtrue, NAV_FAR, 400 );
	for ( i = 0; i < n; i++ ) {
		if ( rob_from[i] >= 400 || ( best >= 0 && rob_from[i] >= rob_from[best] ) ) {
			continue;
		}
		Nav_NodeOrigin( i, p );
		if ( Rob_Flat( p, mid ) > 110 ) {
			best = i;
		}
	}
	if ( best < 0 ) {
		return qfalse;
	}
	Nav_NodeOrigin( best, robBots[bs->client].pathTo );
	robBots[bs->client].pathLen = Nav_PathTo( rob_from, best, NAV_FAR, robBots[bs->client].path, ROB_PATH );
	robBots[bs->client].pathTime = 0;
	robBots[bs->client].yieldUntil = FloatTime() + 1.5f;
	return Rob_FollowPath( bs );
}

// down from a mate's head: it can't jump or climb with somebody on it
static qboolean Rob_GetOff( bot_state_t *bs ) {
	robBot_t *b = &robBots[bs->client];
	int i, under = bs->cur_ps.groundEntityNum;
	float best = 0;

	if ( b->offUntil > FloatTime() ) {
		trap_EA_Move( bs->client, b->offDir, 400 );
		return qtrue;
	}
	if ( under >= MAX_CLIENTS ) {
		b->onHead = 0;
		return qfalse;
	}
	// it may be just passing by
	if ( ++b->onHead < 4 ) {
		return qfalse;
	}
	for ( i = 0; i < 16; i++ ) {
		playerState_t ps = bs->cur_ps;
		float yaw = i * M_PI / 8, far;
		vec3_t dir;
		VectorSet( dir, cos( yaw ), sin( yaw ), 0 );
		if ( !Rob_Predict( bs, &ps, dir, 400, qfalse, 500 ) || ps.groundEntityNum == under || Rob_Falls( bs, ps.origin ) ) {
			continue;
		}
		far = Rob_Flat( ps.origin, g_entities[under].r.currentOrigin ) + random() * 20;
		if ( far > best ) {
			best = far;
			VectorCopy( dir, b->offDir );
		}
	}
	if ( best < 20 ) {
		return qfalse;
	}
	b->onHead = 0;
	b->offUntil = FloatTime() + 0.5f;
	trap_EA_Move( bs->client, b->offDir, 400 );
	return qtrue;
}

// to the nearest of some nodes; where: what they're for
static qboolean Rob_GoToNodes( bot_state_t *bs, const int *nodes, int num, const vec3_t where ) {
	navGoal_t from;
	int i, k, best = -1;

	if ( robBots[bs->client].pathLen && Distance( where, robBots[bs->client].pathTo ) < 64 &&
		robBots[bs->client].pathTime > FloatTime() ) {
		return Rob_FollowPath( bs );
	}
	if ( robBots[bs->client].node < 0 ) {
		return qfalse;
	}
	from.node = robBots[bs->client].node;
	from.cost = 0;
	// it's mostly close by; all of a big map takes a while
	for ( k = 0; k < 3 && best < 0; k++ ) {
		static const int until[] = { 250, 1000, NAV_FAR };
		Nav_Fill( rob_from, &from, 1, qtrue, NAV_FAR, until[k] );
		for ( i = 0; i < num; i++ ) {
			if ( rob_from[nodes[i]] < NAV_FAR && ( best < 0 || rob_from[nodes[i]] < rob_from[best] ) ) {
				best = nodes[i];
			}
		}
	}
	robBots[bs->client].pathLen = best < 0 ? 0 : Nav_PathTo( rob_from, best, NAV_FAR, robBots[bs->client].path, ROB_PATH );
	VectorCopy( where, robBots[bs->client].pathTo );
	robBots[bs->client].pathTime = FloatTime() + 2.0f;
	return robBots[bs->client].pathLen && Rob_FollowPath( bs );
}

/*
==================
Dynamite
==================
*/

// away from dynamite about to go off at blast, to the nearest safe spot
static void Rob_PickRetreat( bot_state_t *bs, vec3_t blast, int ignore ) {
	navGoal_t from;
	int t, i, n = Nav_NumNodes();

	VectorCopy( blast, robBots[bs->client].danger );
	robBots[bs->client].pathLen = 0;
	if ( robBots[bs->client].node < 0 ) {
		return;
	}
	from.node = robBots[bs->client].node;
	from.cost = 0;
	Nav_Fill( rob_from, &from, 1, qtrue, NAV_FAR, 600 );
	// far enough away, if there's time for that; else behind something
	for ( t = -260; t <= 600; t += 20 ) {
		qboolean far = t < 0;
		int after = far ? t + 260 : t;
		for ( i = 0; i < n; i++ ) {
			vec3_t p;
			if ( rob_from[i] < after || rob_from[i] >= after + 20 ) {
				continue;
			}
			Nav_NodeOrigin( i, p );
			if ( far ? Distance( blast, p ) < 250 : !BotBR_SafeFrom( blast, p, ignore ) ) {
				continue;
			}
			robBots[bs->client].pathLen = Nav_PathTo( rob_from, i, NAV_FAR, robBots[bs->client].path, ROB_PATH );
			VectorCopy( p, robBots[bs->client].pathTo );
			VectorCopy( p, bs->br_retreat );
			robBots[bs->client].pathTime = 0;
			if ( bot_br_debug.integer ) {
				G_Printf( "ROBFLEE %d t=%.1f at (%.0f %.0f %.0f) from (%.0f %.0f %.0f) to (%.0f %.0f %.0f) in %d, %d steps\n", bs->client, FloatTime(),
					bs->origin[0], bs->origin[1], bs->origin[2], blast[0], blast[1], blast[2], p[0], p[1], p[2], rob_from[i], robBots[bs->client].pathLen );
			}
			return;
		}
	}
	if ( bot_br_debug.integer ) {
		G_Printf( "ROBFLEE %d nowhere to go\n", bs->client );
	}
}

// clear of dynamite about to go off; qtrue while that's what matters
static qboolean Rob_Flee( bot_state_t *bs ) {
	vec3_t where;
	int ignore = ENTITYNUM_NONE;

	if ( BotBR_FindDanger( bs, where, &ignore ) ) {
		if ( bs->br_fleeUntil < FloatTime() || Distance( where, robBots[bs->client].danger ) > 64 ||
			!robBots[bs->client].pathLen ) {
			Rob_PickRetreat( bs, where, ignore );
		}
		bs->br_fleeUntil = FloatTime() + 0.5f;
	}
	if ( bs->br_fleeUntil < FloatTime() ) {
		return qfalse;
	}
	robBots[bs->client].fleeing = qtrue;
	if ( !Rob_FollowPath( bs ) ) {
		trap_EA_Move( bs->client, vec3_origin, 0 );
	}
	robBots[bs->client].fleeing = qfalse;
	return qtrue;
}


static void Rob_SetState( bot_state_t *bs, int state ) {
	bs->br_state = state;
	bs->br_stateTime = FloatTime();
}

static qboolean Rob_EnemyNear( bot_state_t *bs ) {
	return bs->enemy >= 0 && bs->enemy < MAX_CLIENTS &&
		Distance( g_entities[bs->enemy].r.currentOrigin, bs->origin ) < 1000;
}

// blow bs->br_door; qtrue while standing there to do it
static qboolean Rob_Breach( bot_state_t *bs ) {
	float elapsed = FloatTime() - bs->br_stateTime;
	vec3_t dir, aim, spot;
	qboolean jump;

	if ( bs->br_state == BRS_NONE ) {
		return qfalse;
	}
	if ( bs->br_door <= 0 || !Rob_Intact( bs->br_door ) ) {
		bs->br_state = BRS_NONE;
		return qfalse;
	}
	if ( bs->br_state == BRS_THROWN ) {
		// Rob_Flee gets the bot clear meanwhile
		if ( elapsed > 5.0f ) {
			Rob_BadThrow( bs->br_door, robBots[bs->client].aimFrom );
			bs->br_state = BRS_NONE;
			bs->br_nextBreach = FloatTime() + 0.5f;
		}
		return qfalse;
	}
	Rob_Stop( bs );
	trap_EA_SelectWeapon( bs->client, WP_DYNAMITE );
	bs->weaponnum = WP_DYNAMITE;
	// another aim once it got pushed away
	if ( bs->br_state == BRS_EQUIP || ( bs->br_state == BRS_LIGHT && Distance( bs->origin, robBots[bs->client].aimFrom ) > 4 ) ) {
		if ( Rob_ThrowAim( bs->origin, bs->br_door, bs->entitynum, aim, spot, &jump ) ) {
			VectorCopy( bs->origin, robBots[bs->client].aimFrom );
			VectorCopy( aim, robBots[bs->client].aim );
			VectorCopy( spot, bs->br_blast );
			bs->br_jumpThrow = jump;
		} else if ( bs->br_state == BRS_EQUIP && Distance( bs->origin, robBots[bs->client].aimFrom ) > 12 ) {
			bs->br_state = BRS_NONE;
			return qfalse;
		}
	}
	VectorSubtract( robBots[bs->client].aim, bs->eye, dir );
	Rob_Face( bs, dir );

	if ( bs->br_state == BRS_EQUIP ) {
		if ( !BotBR_HasDynamite( &bs->cur_ps ) || elapsed > 3.0f || Rob_EnemyNear( bs ) ) {
			bs->br_state = BRS_NONE;
			bs->br_nextBreach = FloatTime() + 2.0f;
			return qfalse;
		}
		if ( bs->cur_ps.weapon == WP_DYNAMITE && bs->cur_ps.weaponstate == WEAPON_READY && bs->cur_ps.weaponTime <= 0 ) {
			bs->flags |= BFL_ATTACK2;	// alt fire lights the fuse
			Rob_SetState( bs, BRS_LIGHT );
		}
	} else if ( bs->br_state == BRS_LIGHT ) {
		if ( bs->cur_ps.weapon != WP_DYNAMITE ) {
			bs->br_state = BRS_NONE;
			return qfalse;
		}
		if ( bs->cur_ps.stats[STAT_WP_MODE] < 0 && elapsed > 0.5f && bs->cur_ps.weaponTime <= 0 ) {
			trap_EA_Attack( bs->client );
			Rob_SetState( bs, BRS_RELEASE );
			if ( bot_br_debug.integer ) {
				G_Printf( "ROBTHROW %d door %d at (%.0f %.0f %.0f) spot (%.0f %.0f %.0f) jump=%d\n", bs->client, bs->br_door,
					bs->origin[0], bs->origin[1], bs->origin[2], bs->br_blast[0], bs->br_blast[1], bs->br_blast[2], bs->br_jumpThrow );
			}
		} else if ( elapsed > 3.0f ) {
			bs->br_state = BRS_NONE;	// it never lit
			bs->br_nextBreach = FloatTime() + 2.0f;
		}
	} else {
		// the stick leaves the hand 460ms after the press, where the bot
		// looks then; a jump peaks about 340ms after takeoff
		if ( bs->br_jumpThrow == 1 && elapsed >= 0.12f ) {
			trap_EA_Jump( bs->client );
			bs->br_jumpThrow = 2;
		}
		if ( BotBR_OwnDynamiteFlying( bs ) || bs->cur_ps.weapon != WP_DYNAMITE || bs->cur_ps.stats[STAT_WP_MODE] >= 0 ||
			elapsed > 1.5f ) {
			Rob_SetState( bs, BRS_THROWN );
			return qfalse;
		}
	}
	return qtrue;
}

/*
==================
The robbery
==================
*/

static robVault_t *Rob_PickVault( bot_state_t *bs ) {
	int i, node = robBots[bs->client].node, best = -1, bestTime = NAV_FAR;

	if ( node < 0 ) {
		return NULL;
	}
	for ( i = 0; i < rob.numVaults; i++ ) {
		int t = rob.vaults[i].time[node];
		if ( bot_br_vault.integer > 0 && bot_br_vault.integer != i + 1 ) {
			continue;
		}
		// taken already
		if ( !g_entities[rob.vaults[i].money].inuse || !g_entities[rob.vaults[i].money].r.linked ||
			( g_entities[rob.vaults[i].money].r.svFlags & SVF_NOCLIENT ) ) {
			continue;
		}
		if ( t < NAV_FAR && i != rob.vault ) {
			t = MIN( t + 3000, NAV_FAR - 1 );
		}
		if ( t < bestTime ) {
			bestTime = t;
			best = i;
		}
	}
	return best < 0 ? NULL : &rob.vaults[best];
}

static qboolean Rob_AnyDynamite( void ) {
	extern bot_state_t *botstates[MAX_CLIENTS];
	int i;

	for ( i = 0; i < level.maxclients; i++ ) {
		if ( Rob_IsMate( NULL, botstates[i] ) && BotBR_HasDynamite( &botstates[i]->cur_ps ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// one robber at a time goes up to the door: the one that's there first
static qboolean Rob_IsBreacher( bot_state_t *bs, robDoor_t *d ) {
	extern bot_state_t *botstates[MAX_CLIENTS];
	int i;

	if ( !BotBR_HasDynamite( &bs->cur_ps ) ) {
		return qfalse;
	}
	for ( i = 0; i < level.maxclients; i++ ) {
		bot_state_t *other = botstates[i];
		if ( !Rob_IsMate( bs, other ) ) {
			continue;
		}
		if ( ( other->br_state != BRS_NONE && other->br_door == d->door ) || ( robBots[i].rank < robBots[bs->client].rank &&
			BotBR_HasDynamite( &other->cur_ps ) ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

// is a mate ahead on the way to the gold? One is enough to get it.
static qboolean Rob_MateFirst( bot_state_t *bs ) {
	extern bot_state_t *botstates[MAX_CLIENTS];
	int i;

	for ( i = 0; i < level.maxclients; i++ ) {
		if ( Rob_IsMate( bs, botstates[i] ) && robBots[i].rank < robBots[bs->client].rank ) {
			return qtrue;
		}
	}
	return qfalse;
}

// gold somebody dropped
static gentity_t *Rob_DroppedGold( void ) {
	int i, j;

	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->classname || Q_stricmp( ent->classname, "item_money" ) || !ent->r.linked ||
			( ent->r.svFlags & SVF_NOCLIENT ) ) {
			continue;
		}
		for ( j = 0; j < rob.numVaults; j++ ) {
			if ( rob.vaults[j].money == i && Distance( ent->r.currentOrigin, rob.vaults[j].origin ) < 8 ) {
				break;
			}
		}
		if ( j == rob.numVaults ) {
			return ent;
		}
	}
	return NULL;
}

static qboolean Rob_FetchGold( bot_state_t *bs, gentity_t *gold ) {
	static int list[512];
	vec3_t mins, maxs, p;
	int i, n, num = 0;

	VectorAdd( gold->r.currentOrigin, tv( -51, -51, -35 ), mins );
	VectorAdd( gold->r.currentOrigin, tv( 51, 51, 35 ), maxs );
	n = Nav_NodesInBox( mins, maxs, list, ARRAY_LEN( list ) );
	for ( i = 0; i < n; i++ ) {
		Nav_NodeOrigin( list[i], p );
		if ( Distance( p, gold->r.currentOrigin ) < 40 && Rob_GoldFrom( p, gold->r.currentOrigin ) == ENTITYNUM_NONE ) {
			list[num++] = list[i];
		}
	}
	return num && Rob_GoToNodes( bs, list, num, gold->r.currentOrigin );
}

// will something that's moving by be in a player's way, where it then is?
static qboolean Rob_RunOver( const vec3_t origin, int time ) {
	int i;

	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		vec3_t mins, maxs, then, now;
		if ( !ent->inuse || !ent->r.linked || ent->s.eType != ET_MOVER || ent->s.pos.trType == TR_STATIONARY ||
			!( ent->r.contents & MASK_PLAYERSOLID ) ) {
			continue;
		}
		// there's no telling where it goes from the end of its track
		if ( ent->s.pos.trType == TR_LINEAR_STOP && time > ent->s.pos.trTime + ent->s.pos.trDuration &&
			origin[0] + 18 > ent->r.absmin[0] - 1000 && origin[0] - 18 < ent->r.absmax[0] + 1000 &&
			origin[1] + 18 > ent->r.absmin[1] && origin[1] - 18 < ent->r.absmax[1] ) {
			return qtrue;
		}
		// as if the player came by instead
		BG_EvaluateTrajectory( &ent->s.pos, level.time, now );
		BG_EvaluateTrajectory( &ent->s.pos, time, then );
		VectorSubtract( now, then, then );
		VectorAdd( origin, then, then );
		VectorAdd( then, tv( -18, -18, -24 ), mins );
		VectorAdd( then, tv( 18, 18, 32 ), maxs );
		if ( trap_EntityContact( mins, maxs, ent ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// would a jump right now get the bot into the box?
static qboolean Rob_LeapWorks( bot_state_t *bs, const playerState_t *from, const vec3_t dir, int msec, const gentity_t *into ) {
	playerState_t ps = *from;
	int i;

	for ( i = 0; i < 30; i++ ) {
		if ( !Rob_Predict( bs, &ps, dir, 400, i == 0, i ? 40 : msec ) || ( i && ps.groundEntityNum != ENTITYNUM_NONE ) ||
			Rob_RunOver( ps.origin, ps.commandTime ) ) {
			return qfalse;
		}
		// well into it, in case it turns out a little different
		if ( ps.origin[0] + 11 > into->r.absmin[0] && ps.origin[0] - 11 < into->r.absmax[0] &&
			ps.origin[1] + 11 > into->r.absmin[1] && ps.origin[1] - 11 < into->r.absmax[1] &&
			ps.origin[2] + 28 > into->r.absmin[2] && ps.origin[2] - 20 < into->r.absmax[2] ) {
			return qtrue;
		}
	}
	return qfalse;
}

/*
A running jump off an edge, as from the train. It only gets far enough from
the last bit before the edge, and the bot can't decide at any time but when
it thinks: so see ahead what it'll come to, and start over while there's room.
*/
static void Rob_Leap( bot_state_t *bs ) {
	static const int speeds[] = { 400, 320, 240, 160, 80, 0 };
	const gentity_t *into = &g_entities[rob.leapInto[robBots[bs->client].leap]];
	vec3_t dir, at;
	int i, k, msec;

	VectorSubtract( robBots[bs->client].pathTo, bs->origin, dir );
	dir[2] = 0;
	if ( fabs( dir[0] ) < 40 ) {
		dir[0] = 0;
	} else if ( fabs( dir[1] ) < 40 ) {
		dir[1] = 0;
	}
	VectorNormalize( dir );
	Rob_LookAlong( bs, dir );
	VectorCopy( robBots[bs->client].pathTo, robBots[bs->client].steer );
	Rob_OnPurpose( bs );
	if ( bs->cur_ps.groundEntityNum == ENTITYNUM_NONE ) {
		trap_EA_Move( bs->client, dir, 400 );
		return;
	}
	msec = Rob_ThinkWait( bs );
	if ( Rob_LeapWorks( bs, &bs->cur_ps, dir, msec, into ) ) {
		trap_EA_Move( bs->client, dir, 400 );
		Rob_Jump( bs );
		return;
	}
	for ( i = 0; i < ARRAY_LEN( speeds ); i++ ) {
		playerState_t ps = bs->cur_ps;
		if ( !Rob_Predict( bs, &ps, dir, speeds[i], qfalse, msec ) ) {
			continue;
		}
		for ( k = 0; k < 8 && ps.groundEntityNum != ENTITYNUM_NONE; k++ ) {
			int next = k & 1 ? msec : 200 - msec;
			if ( Rob_LeapWorks( bs, &ps, dir, next, into ) ) {
				if ( bot_br_debug.integer ) {
					G_Printf( "ROBRUN %d msec=%d speed=%d jump in %d\n", bs->client, msec, speeds[i], k + 1 );
				}
				trap_EA_Move( bs->client, dir, speeds[i] );
				return;
			}
			if ( !Rob_Predict( bs, &ps, dir, 400, qfalse, next ) ) {
				break;
			}
		}
	}
	// back to the start of it
	if ( bot_br_debug.integer ) {
		G_Printf( "ROBRUN %d msec=%d none\n", bs->client, msec );
	}
	Nav_NodeOrigin( rob.escapes[robBots[bs->client].leap].node, at );
	Rob_Creep( bs, at, 60 );
}

static void Rob_Escape( bot_state_t *bs ) {
	int i, node = robBots[bs->client].node, on = bs->cur_ps.groundEntityNum;

	if ( rob.numEscapes && rob.leap[0] && on < ENTITYNUM_WORLD && g_entities[on].s.pos.trType != TR_STATIONARY ) {
		// landed on something that's passing by: on from there
		const gentity_t *into = &g_entities[rob.leapInto[0]];
		vec3_t dir;
		for ( i = 0; i < 2; i++ ) {
			dir[i] = Com_Clamp( into->r.absmin[i], into->r.absmax[i], bs->origin[i] ) - bs->origin[i];
		}
		dir[2] = 0;
		VectorNormalize( dir );
		Rob_LookAlong( bs, dir );
		trap_EA_Move( bs->client, dir, 400 );
		robBots[bs->client].leapUntil = 0;
		return;
	}
	if ( robBots[bs->client].leapUntil > FloatTime() ) {
		Rob_Leap( bs );
		return;
	}
	if ( Rob_Follow( bs, rob.escapeTime ) || node < 0 ) {
		return;
	}
	for ( i = 0; i < rob.numEscapes; i++ ) {
		if ( rob.escapes[i].node == node && rob.leap[i] ) {
			VectorCopy( rob.leapTo[i], robBots[bs->client].pathTo );
			robBots[bs->client].leap = i;
			robBots[bs->client].leapUntil = FloatTime() + 5;
			robBots[bs->client].pathLen = 0;
			Rob_Leap( bs );
			return;
		}
	}
}

/*
Who goes first: the one with the gold, the one with the stick, then whoever
is furthest
*/
static int Rob_Rank( bot_state_t *bs ) {
	robVault_t *v;
	int door;
	robDoor_t *d;

	if ( bs->cur_ps.powerups[PW_GOLD] ) {
		return bs->client;
	}
	if ( bs->br_state != BRS_NONE && bs->br_state != BRS_THROWN ) {
		return MAX_CLIENTS;
	}
	v = Rob_PickVault( bs );
	if ( !v ) {
		return 1000000 + bs->client;
	}
	door = Rob_DoorOnWay( v, robBots[bs->client].node );
	d = door > 0 && door != ENTITYNUM_NONE ? Rob_Door( door ) : NULL;
	if ( d ) {
		return 100 + d->time[robBots[bs->client].node] * 8 + bs->client + ( BotBR_HasDynamite( &bs->cur_ps ) ? 0 : 600000 );
	}
	return 100 + v->time[robBots[bs->client].node] * 8 + bs->client;
}

static vec_t *Rob_Middle( int entnum ) {
	static vec3_t mid;

	VectorAdd( g_entities[entnum].r.absmin, g_entities[entnum].r.absmax, mid );
	VectorScale( mid, 0.5f, mid );
	return mid;
}

/*
A way that turned out bad: another one from now on, if there is one, until the
map ends
*/
static void Rob_Trouble( const vec3_t where, int amount ) {
	vec3_t mins, maxs;
	int i, n;

	VectorAdd( where, tv( -40, -40, -60 ), mins );
	VectorAdd( where, tv( 40, 40, 60 ), maxs );
	n = Nav_NodesInBox( mins, maxs, rob_list, ARRAY_LEN( rob_list ) );
	for ( i = 0; i < n; i++ ) {
		rob.trouble[rob_list[i]] = MIN( rob.trouble[rob_list[i]] + amount, 250 );
	}
	rob.stamp = 0;
}

// a robber died: of the way it went rather than of an enemy?
void Rob_Died( int client, int meansOfDeath ) {
	vec3_t p;

	if ( !Rob_Valid() || g_goldescaped || ( meansOfDeath != MOD_FALLING && meansOfDeath != MOD_TRIGGER_HURT &&
		meansOfDeath != MOD_WATER && meansOfDeath != MOD_LAVA && meansOfDeath != MOD_SLIME ) ||
		!g_entities[client].client->ps.persistant[PERS_ROBBER] || robBots[client].node < 0 ||
		!( g_entities[client].r.svFlags & SVF_BOT ) ) {
		return;
	}
	Nav_NodeOrigin( robBots[client].node, p );
	if ( bot_br_debug.integer ) {
		G_Printf( "ROBTROUBLE %d died by (%.0f %.0f %.0f)\n", client, p[0], p[1], p[2] );
	}
	Rob_Trouble( p, 120 );
}

// hasn't got on for a while, for all it tried?
static void Rob_MindTrouble( bot_state_t *bs ) {
	vec3_t p;

	if ( Distance( bs->origin, robBots[bs->client].onPos ) > 60 ||
		robBots[bs->client].yieldUntil > FloatTime() ) {
		VectorCopy( bs->origin, robBots[bs->client].onPos );
		robBots[bs->client].onTime = FloatTime();
		return;
	}
	if ( FloatTime() - robBots[bs->client].onTime < 8 || !robBots[bs->client].chainLen || g_goldescaped ) {
		return;
	}
	robBots[bs->client].onTime = FloatTime() - 4;
	Nav_NodeOrigin( robBots[bs->client].chain[MIN( robBots[bs->client].chainLen - 1, 3 )], p );
	if ( bot_br_debug.integer ) {
		G_Printf( "ROBTROUBLE %d at (%.0f %.0f %.0f) ahead (%.0f %.0f %.0f)\n", bs->client, bs->origin[0], bs->origin[1], bs->origin[2],
			p[0], p[1], p[2] );
	}
	Rob_Trouble( p, 60 );
}

/*
A player a door has closed on, or that landed a bit too far into a mate or
some seam of the map, can't move at all. Out to the nearest spot where it can.
*/
static void Rob_WorkFree( bot_state_t *bs ) {
	gentity_t *ent = &g_entities[bs->entitynum];
	vec3_t mins, maxs, p, best;
	float bestDist = 1e9f;
	trace_t tr;
	int i, n;

	trap_Trace_New( &tr, bs->origin, ent->r.mins, ent->r.maxs, bs->origin, bs->client, MASK_PLAYERSOLID | CONTENTS_MOVER );
	if ( !tr.startsolid ) {
		// the two don't agree on everything
		trap_Trace( &tr, bs->origin, ent->r.mins, ent->r.maxs, bs->origin, bs->client, MASK_PLAYERSOLID | CONTENTS_MOVER );
	}
	// wedged in, it may still hop on the spot; a stick takes standing still
	if ( g_goldescaped || ( bs->br_state != BRS_NONE && bs->br_state != BRS_THROWN ) || Rob_Flat( bs->origin, robBots[bs->client].freePos ) > 2 ) {
		VectorCopy( bs->origin, robBots[bs->client].freePos );
		robBots[bs->client].freeTime = FloatTime();
		return;
	}
	// there are other ways to get wedged in; Rob_OnPurpose tells that from
	// waiting
	if ( FloatTime() - robBots[bs->client].freeTime < ( tr.startsolid ? 1.5f : 4.0f ) ) {
		return;
	}
	VectorAdd( bs->origin, tv( -48, -48, -40 ), mins );
	VectorAdd( bs->origin, tv( 48, 48, 40 ), maxs );
	n = Nav_NodesInBox( mins, maxs, rob_list, ARRAY_LEN( rob_list ) );
	for ( i = 0; i < n; i++ ) {
		Nav_NodeOrigin( rob_list[i], p );
		p[2] += 1;
		if ( Distance( p, bs->origin ) >= bestDist || Rob_Flat( p, bs->origin ) < 3 ) {
			continue;
		}
		trap_Trace_New( &tr, p, ent->r.mins, ent->r.maxs, p, bs->client, MASK_PLAYERSOLID | CONTENTS_MOVER );
		if ( !tr.startsolid ) {
			bestDist = Distance( p, bs->origin );
			VectorCopy( p, best );
		}
	}
	robBots[bs->client].freeTime = FloatTime();
	if ( bestDist > 48 ) {
		return;
	}
	if ( bot_br_debug.integer ) {
		G_Printf( "ROBFREE %d (%.0f %.0f %.0f) to (%.0f %.0f %.0f)\n", bs->client, bs->origin[0], bs->origin[1], bs->origin[2],
			best[0], best[1], best[2] );
	}
	VectorCopy( best, ent->client->ps.origin );
	VectorClear( ent->client->ps.velocity );
	VectorCopy( best, ent->r.currentOrigin );
	VectorCopy( best, bs->origin );
	trap_LinkEntity( ent );
}

/*
Called after the AI nodes ran, before anything below that moves the bot;
qfalse while nobody may move
*/
qboolean Rob_Begin( bot_state_t *bs ) {
	int node = Nav_NodeAt( bs->origin, bs->client );

	robBots[bs->client].doing = "?";
	robBots[bs->client].thinkMsec = Com_Clamp( 20, 180, level.time - robBots[bs->client].thinkTime );
	robBots[bs->client].thinkTime = level.time;
	if ( node >= 0 && ( bs->cur_ps.groundEntityNum != ENTITYNUM_NONE || robBots[bs->client].node < 0 ) ) {
		robBots[bs->client].node = node;
	}
	if ( level.time < g_roundstarttime + 200 ) {
		robBots[bs->client].edgeUntil = robBots[bs->client].leapUntil = robBots[bs->client].dodgeUntil = 0;
		robBots[bs->client].pathLen = 0;
		robBots[bs->client].loudUntil = 0;
		robBots[bs->client].health = 0;
		Rob_OnPurpose( bs );
		robBots[bs->client].node = node;
	}
	if ( level.time < g_roundstarttime + level.roundNoMoveTime ) {
		Rob_OnPurpose( bs );
		return qfalse;
	}

	// without an enemy the AI nodes may be shooting at something in the way;
	// with a stick of dynamite at hand, that'd throw it
	if ( bs->enemy < 0 || bs->br_state != BRS_NONE ) {
		trap_EA_ResetInput( bs->client );
		bs->flags &= ~( BFL_ATTACK | BFL_ATTACK2 );
	}
	// that's for bots that know no better
	g_entities[bs->client].client->botIgnoreClipUntil = level.time + 500;
	return qtrue;
}

/*
For a defender (ai_guard.c), which has no robbery to do: on along the way set
by Rob_SetPath. qfalse at the end of it, or when the bot has lost it.
*/
qboolean Rob_GuardWalk( bot_state_t *bs ) {
	if ( !robBots[bs->client].pathLen ) {
		return qfalse;
	}
	return Rob_FollowPath( bs );
}

// what goes before that: off others' heads, clear of dynamite, out of the way
qboolean Rob_GuardBusy( bot_state_t *bs ) {
	Rob_WorkFree( bs );
	robBots[bs->client].chainLen = 0;
	robBots[bs->client].rank = bs->client;
	return Rob_GetOff( bs ) || Rob_Flee( bs ) || Rob_Yield( bs );
}

void Rob_Wait( bot_state_t *bs ) {
	if ( Rob_OffHatch( bs ) ) {
		return;
	}
	Rob_OnPurpose( bs );
	trap_EA_Move( bs->client, vec3_origin, 0 );
}

// going nowhere because of a fight
void Rob_Fighting( bot_state_t *bs ) {
	robBots[bs->client].chainLen = 0;
	Rob_OnPurpose( bs );
}

// a step to the side and the like in one; qfalse when there's no room for it
qboolean Rob_FightStep( bot_state_t *bs, const vec3_t dir ) {
	playerState_t ps = bs->cur_ps;
	vec3_t flat;

	VectorSet( flat, dir[0], dir[1], 0 );
	if ( VectorNormalize( flat ) < 0.01f ) {
		return qfalse;
	}
	if ( ps.groundEntityNum != ENTITYNUM_NONE &&
		( !Rob_Predict( bs, &ps, flat, 400, qfalse, 250 ) || Rob_Falls( bs, ps.origin ) ||
			Rob_Flat( ps.origin, bs->origin ) < 12 ) ) {
		return qfalse;
	}
	trap_EA_Move( bs->client, flat, 400 );
	return qtrue;
}

int Rob_Node( bot_state_t *bs ) {
	return robBots[bs->client].node;
}

// time: from where the bot is to everywhere
void Rob_SetPath( bot_state_t *bs, const unsigned short *time, int node ) {
	robBots[bs->client].pathLen = Nav_PathTo( time, node, NAV_FAR, robBots[bs->client].path, ROB_PATH );
	Nav_NodeOrigin( node, robBots[bs->client].pathTo );
	robBots[bs->client].pathTime = 0;
}

int Rob_Vaults( void ) {
	return rob.numVaults;
}

// the gold's entity, and where it can be picked up from
int Rob_VaultGoals( int vault, const navGoal_t **goals, int *num ) {
	*goals = rob.vaults[vault].goals;
	*num = rob.vaults[vault].numGoals;
	return rob.vaults[vault].money;
}

int Rob_Escapes( const navGoal_t **goals ) {
	*goals = rob.escapes;
	return rob.numEscapes;
}

static void Rob_Act( bot_state_t *bs ) {
	int node, carrier, door, i;
	robVault_t *v;
	robDoor_t *d;
	gentity_t *gold;

	if ( !Rob_Begin( bs ) ) {
		return;
	}
	node = robBots[bs->client].node;
	if ( node >= 0 && rob.escapeTime[node] >= NAV_FAR && !Rob_PickVault( bs ) &&
		( node = Rob_LiveNode( bs, rob.escapeTime ) ) >= 0 ) {
		robBots[bs->client].node = node;
	}
	if ( node >= 0 ) {
		rob.used[node] = 1;
	}
	Rob_WorkFree( bs );
	robBots[bs->client].chainLen = 0;
	robBots[bs->client].rank = Rob_Rank( bs );
	Rob_Quiet( bs, Rob_ShouldSneak( bs ) );
	if ( bs->cur_ps.powerups[PW_GOLD] ) {
		bs->br_state = BRS_NONE;
		BotBR_PutAwayDynamite( bs );
		robBots[bs->client].doing = "escape";
		Rob_Escape( bs );
		return;
	}
	robBots[bs->client].doing = "get off";
	if ( ( bs->br_state == BRS_NONE || bs->br_state == BRS_THROWN ) && Rob_GetOff( bs ) ) {
		return;
	}
	robBots[bs->client].doing = "breach";
	if ( Rob_Breach( bs ) ) {
		Rob_OnPurpose( bs );
		return;
	}
	robBots[bs->client].doing = "flee";
	if ( Rob_Flee( bs ) ) {
		return;
	}
	if ( bs->br_state == BRS_NONE ) {
		BotBR_PutAwayDynamite( bs );
	}
	robBots[bs->client].doing = "yield";
	if ( Rob_Yield( bs ) ) {
		return;
	}
	robBots[bs->client].doing = "buy";
	if ( BotIsBuying( bs ) ) {
		goto wait;
	}
	if ( bs->enemy >= 0 && bs->ainode == AINode_Battle_Fight ) {
		Rob_OnPurpose( bs );
		return;
	}

	robBots[bs->client].doing = "follow";
	carrier = BotBR_GoldCarrier();
	if ( carrier >= 0 ) {
		// tag along behind: ahead of the carrier it would be in the way
		vec3_t to;
		int there;
		VectorCopy( level.clients[carrier].ps.origin, to );
		if ( Distance( to, bs->origin ) > 200 && ( there = Nav_NodeAt( to, carrier ) ) >= 0 &&
			Rob_GoToNodes( bs, &there, 1, to ) ) {
			return;
		}
		goto wait;
	}
	robBots[bs->client].doing = "fetch";
	gold = Rob_DroppedGold();
	if ( gold && Rob_FetchGold( bs, gold ) ) {
		return;
	}
	robBots[bs->client].doing = "gold";
	v = Rob_PickVault( bs );
	node = robBots[bs->client].node;
	if ( !v || node < 0 ) {
		goto wait;
	}
	door = Rob_DoorOnWay( v, node );
	if ( door < 0 ) {
		goto wait;
	}
	if ( door == ENTITYNUM_NONE || ( g_entities[door].s.weapon != WP_DYNAMITE && !Rob_AnyDynamite() ) ) {
		vec3_t ahead;
		const navEdge_t *e = Nav_Next( v->time, node, NAV_FAR );
		if ( e ) {
			Nav_NodeOrigin( e->to, ahead );
			if ( Rob_Burning( ahead ) ) {
				goto wait;
			}
		}
		if ( v->time[node] < 300 && Rob_MateFirst( bs ) ) {
			goto wait;
		}
		if ( Rob_Follow( bs, v->time ) ) {
			return;
		}
		// standing there and still without it: the last bit straight at it,
		// and if that's no good, from each of the other spots
		i = robBots[bs->client].reachFor == level.startTime + g_roundstarttime ?
			( level.time - robBots[bs->client].reachTime ) / 800 : 0;
		if ( !i && robBots[bs->client].reachFor != level.startTime + g_roundstarttime ) {
			robBots[bs->client].reachFor = level.startTime + g_roundstarttime;
			robBots[bs->client].reachTime = level.time;
		}
		if ( i % 2 && v->numGoals ) {
			vec3_t spot;
			Nav_NodeOrigin( v->goals[( i / 2 ) % v->numGoals].node, spot );
			Rob_Steer( bs, spot, 200 );
			return;
		}
		Rob_Steer( bs, v->origin, 200 );
		return;
	}
	robBots[bs->client].doing = "door";
	d = Rob_Door( door );
	if ( !d || d->time[node] >= NAV_FAR || Rob_Burning( Rob_Middle( door ) ) ) {
		goto wait;
	}
	if ( !Rob_IsBreacher( bs, d ) ) {
		// not right behind, to be able to get away from the blast
		if ( d->time[node] > 400 && Rob_Follow( bs, d->time ) ) {
			return;
		}
		goto wait;
	}
	if ( Rob_Follow( bs, d->time ) ) {
		return;
	}
	if ( bs->br_nextBreach < FloatTime() && !Rob_EnemyNear( bs ) ) {
		vec3_t aim, spot, at;
		qboolean jump;
		int ok;
		if ( !Rob_Stop( bs ) ) {
			return;
		}
		ok = Rob_ThrowAim( bs->origin, door, bs->entitynum, aim, spot, &jump );
		Nav_NodeOrigin( node, at );
		if ( ok < 2 && Rob_Flat( at, bs->origin ) > 2 && FloatTime() - robBots[bs->client].stuckTime < 1.0f ) {
			Rob_Steer( bs, at, 120 );	// it worked from there
			return;
		}
		if ( ok || Rob_ThrowAim( at, door, bs->entitynum, aim, spot, &jump ) ) {
			bs->br_door = door;
			bs->br_jumpThrow = jump;
			VectorCopy( aim, robBots[bs->client].aim );
			VectorCopy( bs->origin, robBots[bs->client].aimFrom );
			VectorCopy( spot, bs->br_blast );
			Rob_SetState( bs, BRS_EQUIP );
			return;
		}
		if ( bot_br_debug.integer ) {
			G_Printf( "ROBNOTHROW %d door %d at (%.0f %.0f %.0f)\n", bs->client, door, bs->origin[0], bs->origin[1], bs->origin[2] );
		}
	}
wait:
	robBots[bs->client].doing = va( "wait to %s", robBots[bs->client].doing );
	if ( Rob_OffHatch( bs ) ) {
		return;
	}
	Rob_OnPurpose( bs );
	trap_EA_Move( bs->client, vec3_origin, 0 );
}

void Rob_Actions( bot_state_t *bs ) {
	Rob_Act( bs );
	Rob_MindTrouble( bs );
	if ( bot_br_debug.integer > 2 ) {
		gentity_t *door = &g_entities[bot_br_debug.integer];
		G_Printf( "ROBSTEP %d t=%d (%.1f %.1f %.1f) vel (%.0f %.0f %.0f) on=%d do=%s edge=%d stuck=%.1f door=%d (%.0f %.0f %.0f)\n", bs->client, level.time,
			bs->origin[0], bs->origin[1], bs->origin[2], bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], bs->cur_ps.velocity[2],
			bs->cur_ps.groundEntityNum, va( "%s->(%.0f %.0f)", robBots[bs->client].doing, robBots[bs->client].steer[0], robBots[bs->client].steer[1] ), robBots[bs->client].edgeUntil > FloatTime() ? robBots[bs->client].edge.type : -1,
			FloatTime() - robBots[bs->client].stuckTime, door->moverState, door->r.currentAngles[0], door->r.currentAngles[1], door->r.currentAngles[2] );
	}
	if ( bot_br_debug.integer && robBots[bs->client].saidTime < FloatTime() ) {
		int *c = robBots[bs->client].chain, n = robBots[bs->client].chainLen;
		vec3_t a = { 0, 0, 0 }, b = { 0, 0, 0 };
		robBots[bs->client].saidTime = FloatTime() + 1;
		if ( robBots[bs->client].node >= 0 ) {
			Nav_NodeOrigin( robBots[bs->client].node, a );
		}
		if ( n ) {
			Nav_NodeOrigin( c[n - 1], b );
		}
		G_Printf( "ROBAT %d t=%.0f left=%d (%.0f %.0f %.0f) %s rank=%d gold=%d node=(%.0f %.0f %.0f) chain=%d to (%.0f %.0f %.0f) edge=%d round=%d esc=%d\n", bs->client,
			FloatTime(), 120 - ( level.time - g_roundstarttime ) / 1000, bs->origin[0], bs->origin[1], bs->origin[2], robBots[bs->client].doing, robBots[bs->client].rank, bs->cur_ps.powerups[PW_GOLD] != 0,
			a[0], a[1], a[2], n, b[0], b[1], b[2],
			robBots[bs->client].edgeUntil > FloatTime() ? robBots[bs->client].edge.type : -1, robBots[bs->client].roundUntil > FloatTime(),
			robBots[bs->client].node >= 0 ? rob.escapeTime[robBots[bs->client].node] : -1 );
	}
}

qboolean Rob_Valid( void ) {
	return rob.valid && rob.levelStart == level.startTime + 1;
}
