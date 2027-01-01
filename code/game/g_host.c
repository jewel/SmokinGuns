/*
===========================================================================
Copyright (C) 2026 Smokin' Guns contributors

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// g_host.c -- servers where every player is the host
//
// With g_everyoneHosts set, any player can use Game Setup and the Bots menu as
// if they were hosting. Their ui reads the server's settings from a config
// string and sends its changes with the "host" client command.

#include "g_local.h"

vmCvar_t	g_everyoneHosts;

char *ConcatArgs( int start );

// what Game Setup shows and may change; the rest of its settings could lock
// people out of a server nobody is sitting at
static const char *hostCvars[] = {
	"scorelimit", "fraglimit", "duellimit", "timelimit", "g_roundtime",
	"g_friendlyFire", "g_chaseonly", "du_enabletrio", "du_forcetrio",
	"sv_maxclients", "sv_hostname", "g_allowVote", "g_teamAutoJoin",
	"g_teamForceBalance", "g_specsareflies", "g_splitChat",
	"g_synchronousClients", "g_spSkill", "bot_minplayers", "g_shuffleMaps", "g_redteam", "g_blueteam",
	"g_gametype", "mapname",
};

/*
==================
G_UpdateHostSettings

Lets the players' menus know the settings
==================
*/
void G_UpdateHostSettings( void ) {
	static int	nextTime;
	char		info[MAX_INFO_STRING];
	char		value[MAX_CVAR_VALUE_STRING];
	int			i;

	if ( nextTime > level.time && nextTime < level.time + 1000 ) {
		return;
	}
	nextTime = level.time + 250;

	info[0] = '\0';
	trap_Cvar_Update( &g_everyoneHosts );
	if ( g_everyoneHosts.integer ) {
		for ( i = 0; i < ARRAY_LEN( hostCvars ); i++ ) {
			trap_Cvar_VariableStringBuffer( hostCvars[i], value, sizeof( value ) );
			Info_SetValueForKey( info, hostCvars[i], value );
		}
	}
	// only goes out when it is different
	trap_SetConfigstring( CS_HOSTSETTINGS, info );
}

static qboolean G_HostCvarAllowed( const char *name ) {
	int i;

	for ( i = 0; i < ARRAY_LEN( hostCvars ); i++ ) {
		if ( !Q_stricmp( name, hostCvars[i] ) ) {
			return Q_stricmp( name, "mapname" ) != 0;
		}
	}
	return qfalse;
}

/*
==================
G_HostCommand

One of the commands in a "host" command. Whatever is run as a console command
has to be put together here from checked parts.
==================
*/
static void G_HostCommand( char *text, int *gametype ) {
	static char	empty[1];
	char	*verb, *arg, *rest, *p;
	int		num;

	for ( p = text; *p; p++ ) {
		if ( *p == '"' || *p == ';' || *p == '\\' || *p == '$' || *p < ' ' ) {
			return;
		}
	}

	verb = COM_Parse( &text );
	if ( !Q_stricmp( verb, "kickbots" ) ) {
		trap_SendConsoleCommand( EXEC_APPEND, "kickbots\n" );
		return;
	}
	if ( !Q_stricmp( verb, "map_restart" ) ) {
		trap_SendConsoleCommand( EXEC_APPEND, "map_restart\n" );
		return;
	}

	// COM_Parse returns the same buffer each time
	if ( !Q_stricmp( verb, "set" ) ) {
		char name[MAX_CVAR_VALUE_STRING];

		Q_strncpyz( name, COM_Parse( &text ), sizeof( name ) );
		rest = text ? text : empty;
		while ( *rest == ' ' ) {
			rest++;
		}
		for ( p = rest + strlen( rest ); p > rest && p[-1] == ' '; p-- ) {
			p[-1] = '\0';
		}
		if ( G_HostCvarAllowed( name ) ) {
			trap_Cvar_Set( name, rest );
			if ( !Q_stricmp( name, "g_gametype" ) ) {
				*gametype = atoi( rest );
			}
		}
	} else if ( !Q_stricmp( verb, "kicknum" ) ) {
		num = atoi( COM_Parse( &text ) );
		// people are for a vote to kick
		if ( num >= 0 && num < level.maxclients && ( g_entities[num].r.svFlags & SVF_BOT ) ) {
			trap_SendConsoleCommand( EXEC_APPEND, va( "kicknum %i\n", num ) );
		}
	} else if ( !Q_stricmp( verb, "map" ) ) {
		arg = COM_Parse( &text );
		if ( arg[0] && !strchr( arg, '/' ) && !strchr( arg, '.' ) ) {
			// the map's name can decide the game type. It has to be set before
			// the map loads: a duel on a map without duels crashes the server
			trap_Cvar_Set( "g_gametype", va( "%i", BG_MapPrefix( arg, *gametype ) ) );
			trap_SendConsoleCommand( EXEC_APPEND, va( "map \"%s\"\n", arg ) );
		}
	} else if ( !Q_stricmp( verb, "addbot" ) ) {
		char	name[MAX_NAME_LENGTH];
		int		skill;

		Q_strncpyz( name, COM_Parse( &text ), sizeof( name ) );
		skill = atoi( COM_Parse( &text ) );
		arg = COM_Parse( &text );
		if ( Q_stricmp( arg, "red" ) && Q_stricmp( arg, "blue" ) ) {
			arg = "";
		}
		trap_SendConsoleCommand( EXEC_APPEND, va( "addbot \"%s\" %i %s\n", name,
			(int)Com_Clamp( 1, 6, skill ), arg ) );
	}
}

/*
==================
Cmd_Host_f

host <command>[|<command>...]

They come together so the bots for a new map are still added after it
==================
*/
void Cmd_Host_f( gentity_t *ent ) {
	char	text[MAX_STRING_CHARS];
	char	*command, *next;
	int		gametype = g_gametype.integer;

	if ( !g_everyoneHosts.integer ) {
		trap_SendServerCommand( ent - g_entities, "print \"Only the host can do that.\n\"" );
		return;
	}

	Q_strncpyz( text, ConcatArgs( 1 ), sizeof( text ) );
	G_LogPrintf( "host: %s: %s\n", ent->client->pers.netname, text );
	for ( command = text; command; command = next ) {
		next = strchr( command, '|' );
		if ( next ) {
			*next++ = '\0';
		}
		G_HostCommand( command, &gametype );
	}

	trap_SendServerCommand( -1, va( "print \"%s^7 changed the game setup\n\"", ent->client->pers.netname ) );
}
