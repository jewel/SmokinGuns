/*
===========================================================================
Records of the games played, to learn from how people play.

With g_recordGames 1, the host writes a text file per map played to
records/ in the game's home directory: where everyone was five times a
second, and every shot, hit, kill and round. It stays on the host and has
neither names nor chat in it; players are only client numbers. Games
without people aren't recorded unless g_recordGames is 2.

Each line starts with what it is and the level time in milliseconds:

  C time client team bot skill                    a player joined or changed
  M time client x y z yaw pitch health weapon f   where one was; f adds up
                                                  1 crouching, 2 walking,
                                                  4 in the air, 8 gold, 16 robber
  S time client weapon target distance offangle   a shot, and the enemy
                                                  nearest the line of fire
  H time attacker victim damage distance weapon   a hit
  K time killer victim means                      a kill
  N time bot enemy offangle distance heard        a bot noticed an enemy,
                                                  this far off its view
  R time round robbers                            a round started
  E time result                                   and how it ended
  A time skill                                    bots with automatic skill
                                                  got another one

scripts/record-stats.py summarizes them.

Released under the GNU General Public License, version 2 or later.
===========================================================================
*/

#include "g_local.h"

#define RECORD_INTERVAL	200		// msec between positions

vmCvar_t g_recordGames;

static struct {
	fileHandle_t	file;
	qboolean		failed;
	int				nextPositions;
	int				team[MAX_CLIENTS];	// as last written, -1 for not in the game
} record;

void G_InitRecord( void ) {
	memset( &record, 0, sizeof( record ) );
	memset( record.team, -1, sizeof( record.team ) );
	trap_Cvar_Register( &g_recordGames, "g_recordGames", "0", CVAR_ARCHIVE );
}

void G_ShutdownRecord( void ) {
	if ( record.file ) {
		trap_FS_FCloseFile( record.file );
		record.file = 0;
	}
}

void QDECL G_Record( const char *fmt, ... ) {
	va_list	argptr;
	char	line[256];

	if ( !record.file ) {
		return;
	}
	va_start( argptr, fmt );
	Q_vsnprintf( line, sizeof( line ) - 1, fmt, argptr );
	va_end( argptr );
	Q_strcat( line, sizeof( line ), "\n" );
	trap_FS_Write( line, strlen( line ), record.file );
}

static qboolean G_RecordPlaying( int i ) {
	gclient_t *client = &level.clients[i];

	return client->pers.connected == CON_CONNECTED && client->sess.sessionTeam < TEAM_SPECTATOR;
}

static qboolean G_RecordWanted( void ) {
	int i;

	if ( g_recordGames.integer != 1 ) {
		return g_recordGames.integer > 1;
	}
	for ( i = 0; i < level.maxclients; i++ ) {
		if ( G_RecordPlaying( i ) && !( g_entities[i].r.svFlags & SVF_BOT ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void G_RecordOpen( void ) {
	char	map[MAX_QPATH], name[MAX_QPATH];
	qtime_t	now;

	trap_Cvar_VariableStringBuffer( "mapname", map, sizeof( map ) );
	trap_RealTime( &now );
	Com_sprintf( name, sizeof( name ), "records/%04i%02i%02i-%02i%02i%02i-%s.txt", now.tm_year + 1900,
		now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec, map );
	trap_FS_FOpenFile( name, &record.file, FS_APPEND );
	if ( !record.file ) {
		G_Printf( "Couldn't write %s\n", name );
		record.failed = qtrue;
		return;
	}
	G_Record( "# smokinguns-record 1 map %s gametype %i", map, g_gametype.integer );
	if ( g_gametype.integer == GT_BR && g_round ) {
		G_Record( "R %i %i %i", level.time, g_round, g_robteam );
	}
}

void G_RunRecord( void ) {
	int i;

	trap_Cvar_Update( &g_recordGames );
	if ( level.time < record.nextPositions ) {
		return;
	}
	record.nextPositions = level.time + RECORD_INTERVAL;
	if ( record.failed || level.intermissiontime || !G_RecordWanted() ) {
		return;
	}
	if ( !record.file ) {
		G_RecordOpen();
	}

	for ( i = 0; i < level.maxclients; i++ ) {
		gentity_t		*ent = &g_entities[i];
		playerState_t	*ps = &level.clients[i].ps;
		int				team = G_RecordPlaying( i ) ? level.clients[i].sess.sessionTeam : -1;

		if ( team != record.team[i] ) {
			record.team[i] = team;
			G_Record( "C %i %i %i %i %.2f", level.time, i, team, ( ent->r.svFlags & SVF_BOT ) != 0,
				( ent->r.svFlags & SVF_BOT ) ? BotGetSkill( i ) : 0 );
		}
		if ( team < 0 || ps->stats[STAT_HEALTH] <= 0 || ps->pm_type != PM_NORMAL ) {
			continue;
		}
		G_Record( "M %i %i %i %i %i %i %i %i %i %i", level.time, i, (int)ps->origin[0], (int)ps->origin[1],
			(int)ps->origin[2], (int)ps->viewangles[YAW], (int)ps->viewangles[PITCH], ps->stats[STAT_HEALTH],
			ps->weapon, ( ps->pm_flags & PMF_DUCKED ? 1 : 0 ) |
			( level.clients[i].pers.cmd.buttons & BUTTON_WALKING ? 2 : 0 ) |
			( ps->groundEntityNum == ENTITYNUM_NONE ? 4 : 0 ) | ( ps->powerups[PW_GOLD] ? 8 : 0 ) |
			( ps->persistant[PERS_ROBBER] ? 16 : 0 ) );
	}
}

// how many degrees off the way someone looks a spot is
float G_AngleOffView( const vec3_t eye, const vec3_t viewangles, const vec3_t spot ) {
	vec3_t	forward, dir;

	AngleVectors( viewangles, forward, NULL, NULL );
	VectorSubtract( spot, eye, dir );
	VectorNormalize( dir );
	return RAD2DEG( acos( Com_Clamp( -1, 1, DotProduct( forward, dir ) ) ) );
}

void G_RecordShot( gentity_t *ent, int weapon ) {
	int		i, target = -1;
	float	best = 180;
	vec3_t	eye;

	if ( !record.file ) {
		return;
	}
	VectorCopy( ent->client->ps.origin, eye );
	eye[2] += ent->client->ps.viewheight;
	for ( i = 0; i < level.maxclients; i++ ) {
		float off;

		if ( i == ent->s.number || !G_RecordPlaying( i ) || level.clients[i].ps.stats[STAT_HEALTH] <= 0 ||
			OnSameTeam( ent, &g_entities[i] ) ) {
			continue;
		}
		off = G_AngleOffView( eye, ent->client->ps.viewangles, level.clients[i].ps.origin );
		if ( off < best ) {
			best = off;
			target = i;
		}
	}
	G_Record( "S %i %i %i %i %i %i", level.time, (int)ent->s.number, weapon, target,
		target < 0 ? 0 : (int)Distance( eye, level.clients[target].ps.origin ), (int)best );
}
