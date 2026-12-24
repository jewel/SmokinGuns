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
// web_sys.c -- the frame loop, game modules and game data in the browser

#include <stdlib.h>
#include <emscripten/emscripten.h>

#include "../client/client.h"
#include "web_local.h"

/*
===============================================================================

These suspend the whole engine until a promise settles (JSPI), so code that
expects reading a file or sleeping to block works unchanged. Key presses and
sound callbacks can still come in meanwhile, so what those touch has to be
safe at any point.

===============================================================================
*/

EM_ASYNC_JS( void, web_wait_frame, ( void ), {
	await Module.host.waitFrame();
} );

EM_ASYNC_JS( void, web_loading_map, ( const char *name, int local ), {
	await Module.host.loadingMap( UTF8ToString( name ), !!local );
} );

EM_ASYNC_JS( int, web_pak_fetch, ( double pos, int len ), {
	return await Module.host.pak.load( pos, len );
} );

// 1 when it was there already, 0 when it has to be fetched first
EM_JS( int, web_pak_read, ( void *buf, double pos, int len ), {
	return Module.host.pak.read( HEAPU8, buf >>> 0, pos, len ) ? 1 : 0;
} );

EM_JS( double, web_pak_size, ( void ), {
	return Module.host.pak ? Module.host.pak.size : 0;
} );

/*
===============
Web_WaitFrame

Until the browser wants the next picture, or for a moment in a hidden tab,
which is never asked for one but has to stay connected
===============
*/
void Web_WaitFrame( void )
{
	web_wait_frame( );
}

/*
===============
Web_LoadingMap

Gets the files the map is known to need all at once, which is much faster than
one at a time as the engine asks for them. A local server needs more.
===============
*/
void Web_LoadingMap( const char *mapname, qboolean local )
{
	web_loading_map( mapname, local );
}

long Web_PakSize( void )
{
	return (long)web_pak_size( );
}

/*
===============
Web_PakRead

Returns the number of bytes read
===============
*/
int Web_PakRead( void *buf, long pos, int len )
{
	long size = Web_PakSize( );

	if ( pos >= size || len <= 0 )
		return 0;
	if ( len > size - pos )
		len = size - pos;

	if ( !web_pak_read( buf, pos, len ) )
	{
		if ( !web_pak_fetch( pos, len ) || !web_pak_read( buf, pos, len ) )
			return 0;
	}
	return len;
}

/*
===============================================================================

The game modules are part of this binary, kept apart from each other and from
the engine by scripts/wasm-isolate-module.py

===============================================================================
*/

typedef void (*dllEntryProc)( intptr_t (*syscallptr)( intptr_t, ... ) );

#define MODULE( name ) \
	extern intptr_t name##_vmMain( int, int, int, int, int, int, int, int, int, int, int, int, int ); \
	extern void name##_dllEntry( intptr_t (*syscallptr)( intptr_t, ... ) ); \
	extern byte __start_##name##_data[], __stop_##name##_data[];

MODULE( cgame )
MODULE( qagame )
MODULE( ui )

#define MODULE_ENTRY( name ) \
	{ #name, name##_vmMain, name##_dllEntry, __start_##name##_data, __stop_##name##_data }

static struct
{
	const char		*name;
	vmMainProc		vmMain;
	dllEntryProc	dllEntry;
	byte			*data, *dataEnd;
	byte			*pristine;		// the data as it was before the first run
} modules[ ] =
{
	MODULE_ENTRY( cgame ),
	MODULE_ENTRY( qagame ),
	MODULE_ENTRY( ui ),
};

/*
===============
Web_LoadModule

Gives the module the fresh data that loading a shared library again would
===============
*/
void *Web_LoadModule( const char *name, vmMainProc *entryPoint,
	intptr_t (*systemcalls)( intptr_t, ... ) )
{
	int i;

	for ( i = 0; i < ARRAY_LEN( modules ); i++ )
	{
		size_t size = modules[ i ].dataEnd - modules[ i ].data;

		if ( strcmp( modules[ i ].name, name ) )
			continue;

		if ( modules[ i ].pristine )
			memcpy( modules[ i ].data, modules[ i ].pristine, size );
		else
		{
			modules[ i ].pristine = malloc( size );
			if ( !modules[ i ].pristine )
				return NULL;
			memcpy( modules[ i ].pristine, modules[ i ].data, size );
		}

		modules[ i ].dllEntry( systemcalls );
		*entryPoint = modules[ i ].vmMain;
		return &modules[ i ];
	}

	return NULL;
}

/*
===============
Web_Command

For the page to run console commands
===============
*/
EMSCRIPTEN_KEEPALIVE void Web_Command( const char *text )
{
	Cbuf_AddText( text );
	Cbuf_AddText( "\n" );
}

/*
===============
Web_ServerRestarted

The relay is back with another server. Whoever was playing there joins again;
the others may be in a game of their own by now.
===============
*/
EMSCRIPTEN_KEEPALIVE void Web_ServerRestarted( void )
{
	if ( clc.state >= CA_CONNECTING && !com_sv_running->integer && !clc.demoplaying ) {
		Cbuf_AddText( "reconnect\n" );
	}
}
