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
// web_input.c -- keyboard and mouse in the browser, in place of sdl_input.c
//
// input.js decides which events are the game's, as the browser keeps some keys
// to itself, and calls the functions here. They may run while the engine is
// suspended halfway a frame, so they only queue events.

#include <emscripten/emscripten.h>

#ifdef USE_INTERNAL_SDL_HEADERS
#	include "SDL.h"
#else
#	include <SDL.h>
#endif

#include "../client/client.h"
#include "../sys/sys_local.h"
#include "web_local.h"

// what the mouse is for at the moment; input.js knows these numbers
typedef enum
{
	MOUSE_NONE,		// loading, or the console is open
	MOUSE_POINT,	// points at things in a menu
	MOUSE_LOOK		// turns the player, which needs the pointer locked
} mouseMode_t;

static mouseMode_t mouseMode;

// where the pointer is, and where the menu's own cursor is, as menus are told
// movement, not positions
static int pointX, pointY;
static int cursorX, cursorY;
static qboolean cursorKnown;

EM_JS( void, web_mouse_mode, ( int mode ), {
	Module.host.input.setMouseMode( mode );
} );

EM_JS( int, web_canvas_width, ( void ), {
	return Math.floor( Module.canvas.clientWidth * devicePixelRatio );
} );

EM_JS( int, web_canvas_height, ( void ), {
	return Math.floor( Module.canvas.clientHeight * devicePixelRatio );
} );

// so that input.js can go by the names the bind command uses
EMSCRIPTEN_KEEPALIVE int Web_KeyNumber( const char *name )
{
	if ( !strcmp( name, "CONSOLE" ) )
		return K_CONSOLE;	// can't be bound, so it has no name there
	return Key_StringToKeynum( name );
}

EMSCRIPTEN_KEEPALIVE void Web_Key( int key, int down )
{
	Com_QueueEvent( 0, SE_KEY, key, down, 0, NULL );
}

EMSCRIPTEN_KEEPALIVE void Web_Char( int ch )
{
	Com_QueueEvent( 0, SE_CHAR, ch, 0, 0, NULL );
}

EMSCRIPTEN_KEEPALIVE void Web_MouseMove( int dx, int dy )
{
	if ( mouseMode == MOUSE_LOOK )
		Com_QueueEvent( 0, SE_MOUSE, dx, dy, 0, NULL );
}

static void IN_MoveCursor( void )
{
	if ( pointX != cursorX || pointY != cursorY )
	{
		Com_QueueEvent( 0, SE_MOUSE, pointX - cursorX, pointY - cursorY, 0, NULL );
		cursorX = pointX;
		cursorY = pointY;
	}
}

/*
===============
Web_MousePoint

Puts the menu's cursor at a place in the canvas, given from 0 to 1. Menus are
640x480 units, stretched to the screen's height and no wider than 16:9.
===============
*/
EMSCRIPTEN_KEEPALIVE void Web_MousePoint( float fx, float fy )
{
	float	width, scale;

	if ( cls.glconfig.vidWidth <= 0 || cls.glconfig.vidHeight <= 0 )
		return;

	width = cls.glconfig.vidWidth;
	if ( width > cls.glconfig.vidHeight * 16.0f / 9.0f )
		width = cls.glconfig.vidHeight * 16.0f / 9.0f;
	scale = cls.glconfig.vidWidth / width;

	pointX = Com_Clamp( 0, SCREEN_WIDTH, ( ( fx - 0.5f ) * scale + 0.5f ) * SCREEN_WIDTH );
	pointY = Com_Clamp( 0, SCREEN_HEIGHT, fy * SCREEN_HEIGHT );

	if ( mouseMode == MOUSE_POINT && cursorKnown )
		IN_MoveCursor( );
}

/*
===============
Web_ReleaseKeys

When the page loses the keyboard it doesn't hear about keys going up
===============
*/
EMSCRIPTEN_KEEPALIVE void Web_ReleaseKeys( void )
{
	int i;

	for ( i = 0; i < MAX_KEYS; i++ )
	{
		if ( keys[ i ].down )
			Com_QueueEvent( 0, SE_KEY, i, qfalse, 0, NULL );
	}
}

/*
===============
IN_Frame
===============
*/
void IN_Frame( void )
{
	mouseMode_t	mode;
	int			catcher = Key_GetCatcher( );
	int			width, height;

	// nothing here uses SDL's own events
	SDL_FlushEvents( SDL_FIRSTEVENT, SDL_LASTEVENT );

	if ( catcher & KEYCATCH_CONSOLE )
		mode = MOUSE_NONE;
	else if ( catcher & ( KEYCATCH_UI | KEYCATCH_CGAME ) )
		mode = MOUSE_POINT;
	else if ( clc.state == CA_ACTIVE )
		mode = MOUSE_LOOK;
	else
		mode = MOUSE_NONE;

	if ( mode != mouseMode )
	{
		mouseMode = mode;
		cursorKnown = qfalse;
	}
	web_mouse_mode( mode );

	if ( mode == MOUSE_POINT )
	{
		if ( cursorKnown )
			IN_MoveCursor( );
		else
		{
			// into the corner, from wherever it was; the next frame moves it
			// on, as movement within one frame is added together
			Com_QueueEvent( 0, SE_MOUSE, -2 * SCREEN_WIDTH, -2 * SCREEN_HEIGHT, 0, NULL );
			cursorX = cursorY = 0;
			cursorKnown = qtrue;
		}
	}

	// follow the size of the canvas; cgame and ui ask for the size each frame
	width = web_canvas_width( );
	height = web_canvas_height( );
	if ( cls.rendererStarted && width >= 64 && height >= 64 &&
		( width != cls.glconfig.vidWidth || height != cls.glconfig.vidHeight ) )
	{
		GLimp_Resize( width, height );
		cls.glconfig.vidWidth = width;
		cls.glconfig.vidHeight = height;
		cls.glconfig.windowAspect = (float)width / height;
		g_console_field_width = width / g_smallchar_width - 2;
		g_consoleField.widthInChars = g_console_field_width;
	}
}

void IN_Init( void *windowData )
{
	Cvar_Get( "in_availableJoysticks", "", CVAR_ROM );
	cursorKnown = qfalse;
}

void IN_Shutdown( void )
{
}

void IN_Restart( void )
{
}
