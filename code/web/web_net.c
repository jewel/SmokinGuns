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
// web_net.c -- packets to and from the game server over a WebSocket
//
// Browsers can't send UDP. The page keeps a WebSocket open to a relay that
// passes each binary message on to the game server as one UDP packet and the
// other way around, so there is a single server here, whatever its address.

#include <emscripten/emscripten.h>

#include "web_local.h"

EM_JS( void, web_net_send, ( const void *data, int length ), {
	Module.host.sendPacket( HEAPU8.slice( data >>> 0, ( data >>> 0 ) + length ) );
} );

// the length of the packet, or -1 when there is none
EM_JS( int, web_net_receive, ( void *data, int maxLength ), {
	const packet = Module.host.receivePacket();
	if ( !packet )
		return -1;
	if ( packet.length > maxLength )
		return 0;
	HEAPU8.set( packet, data >>> 0 );
	return packet.length;
} );

void Web_StringToAdr( netadr_t *a )
{
	Com_Memset( a, 0, sizeof( *a ) );
	a->type = NA_IP;
	a->ip[ 0 ] = 10;
	a->ip[ 3 ] = 1;
}

void Web_SendPacket( int length, const void *data )
{
	web_net_send( data, length );
}

int Web_GetPacket( byte *data, int maxLength )
{
	return web_net_receive( data, maxLength );
}
