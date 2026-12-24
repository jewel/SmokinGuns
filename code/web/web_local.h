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
#ifndef WEB_LOCAL_H
#define WEB_LOCAL_H

// The browser build's stand-ins for the operating system. The JavaScript side
// is in client.js, reached through the emscripten Module object as Module.host.

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"

// the name the game data goes by; it is fetched piece by piece, see pak.js
#define WEB_PAK_PATH "/data.pk3"

// web_sys.c
void Web_WaitFrame( void );
void *Web_LoadModule( const char *name, vmMainProc *entryPoint,
	intptr_t (*systemcalls)( intptr_t, ... ) );
void Web_LoadingMap( const char *mapname, qboolean local );
long Web_PakSize( void );
int Web_PakRead( void *buf, long pos, int len );

// sdl_glimp.c
void GLimp_Resize( int width, int height );

// web_net.c
void Web_StringToAdr( netadr_t *a );
void Web_SendPacket( int length, const void *data );
int Web_GetPacket( byte *data, int maxLength );

#endif
