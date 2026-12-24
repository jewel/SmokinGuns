/*
===========================================================================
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

// Crash logs for Linux and macOS. Each crash gets a file of its own in the
// "crashes" directory of the state path (~/.local/state/SmokinGuns/crashes on
// Linux), and the system's crash handler, such as Ubuntu's apport, gets a
// core dump of the game as it was when it crashed.
// scripts/crash-trace.py finds the names of the functions in a log.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE	// dladdr
#endif

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "sys_local.h"

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

#if defined( __GLIBC__ ) || defined( __APPLE__ )
#include <execinfo.h>
#define HAVE_BACKTRACE
#endif

#define CRASH_LOG_DAYS 90
#define CRASH_LOG_PREFIX "crash-"
#define MAX_FRAMES 100

/*
==================
Sys_CrashLogDir
==================
*/
static const char *Sys_CrashLogDir( void )
{
	static char dir[ MAX_OSPATH ];
	const char *statePath = Cvar_VariableString( "fs_homestatepath" );

	// crashed before the file system was up
	if( !statePath[ 0 ] )
		statePath = Sys_DefaultHomeStatePath( );
	if( !statePath || !statePath[ 0 ] )
		return NULL;

	Com_sprintf( dir, sizeof( dir ), "%s/crashes", statePath );
	return dir;
}

/*
==================
Sys_CrashPrintf
==================
*/
static Q_PRINTF_FUNC( 2, 3 ) void Sys_CrashPrintf( int f, const char *fmt, ... )
{
	char text[ 2048 ];
	va_list argptr;

	va_start( argptr, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	// nothing can be done about a failure
	if( write( f, text, strlen( text ) ) < 0 )
		return;
}

#ifdef HAVE_BACKTRACE
/*
==================
Sys_WriteBacktrace
==================
*/
static void Sys_WriteBacktrace( int f )
{
	void *frames[ MAX_FRAMES ];
	int count = backtrace( frames, MAX_FRAMES );
	const char *exe = Sys_ExecutablePath( );
	Dl_info self;
	int i;

	if( !dladdr( (void *)Sys_WriteBacktrace, &self ) )
		self.dli_fbase = NULL;

	Sys_CrashPrintf( f, "\nBacktrace (scripts/crash-trace.py adds the function names):\n" );

	for( i = 0; i < count; i++ )
	{
		char target[ MAX_OSPATH ];
		const char *module;
		Dl_info info;

		if( !dladdr( frames[ i ], &info ) || !info.dli_fname )
		{
			Sys_CrashPrintf( f, "#%-2d %p\n", i, frames[ i ] );
			continue;
		}

		// the game modules are loaded from memory (see
		// Sys_WriteMemoryLibrary), where the link has their name
		module = info.dli_fname;
		if( info.dli_fbase == self.dli_fbase && exe[ 0 ] )
		{
			// the loader goes by argv[0], which Sys_Dirname cut short
			module = exe;
		}
		else if( !Q_strncmp( module, "/proc/self/fd/", 14 ) )
		{
			ssize_t len = readlink( module, target, sizeof( target ) - 1 );

			if( len > 0 )
			{
				char *deleted;

				target[ len ] = '\0';
				if( ( deleted = strstr( target, " (deleted)" ) ) != NULL )
					*deleted = '\0';
				module = target;
			}
		}

		Sys_CrashPrintf( f, "#%-2d %s+0x%lx%s%s\n", i, module,
			(unsigned long)( (char *)frames[ i ] - (char *)info.dli_fbase ),
			info.dli_sname ? " " : "", info.dli_sname ? info.dli_sname : "" );
	}
}
#endif

/*
==================
Sys_WriteCrashLog

Writes the reason, the state of the game and the last of the console to a new
file. Returns its path, or NULL when it can't be written.

This runs when anything may be broken, so it uses the system directly, and
doesn't allocate memory.
==================
*/
const char *Sys_WriteCrashLog( const char *reason, qboolean trace )
{
	static char path[ MAX_OSPATH ];
	const char *dir = Sys_CrashLogDir( );
	char buffer[ 1024 ], date[ 64 ];
	time_t now = time( NULL );
	struct tm *local = localtime( &now );
	unsigned int size;
	int f;

	if( !dir || !local )
		return NULL;

	// the state path itself is missing when we crash early
	Q_strncpyz( buffer, dir, sizeof( buffer ) );
	*strrchr( buffer, '/' ) = '\0';
	mkdir( buffer, 0750 );
	mkdir( dir, 0750 );

	strftime( date, sizeof( date ), "%Y-%m-%d-%H%M%S", local );
	Com_sprintf( path, sizeof( path ), "%s/" CRASH_LOG_PREFIX "%s-%d.txt", dir, date, (int)getpid( ) );

	f = open( path, O_CREAT | O_APPEND | O_WRONLY, 0640 );
	if( f == -1 )
		return NULL;

	strftime( date, sizeof( date ), "%Y-%m-%d %H:%M:%S %z", local );
	Sys_CrashPrintf( f, "%s\n\nDate:    %s\nVersion: %s %s (%s)\nBinary:  %s\nRunning: %d seconds\n",
		reason, date, Q3_VERSION, PLATFORM_STRING, PRODUCT_DATE, Sys_ExecutablePath( ),
		Sys_Milliseconds( ) / 1000 );
	Sys_CrashPrintf( f, "Hosting: %s\nMap:     %s\nGametype: %s\n",
		com_sv_running && com_sv_running->integer ? "yes" : "no",
		Cvar_VariableString( "mapname" ), Cvar_VariableString( "g_gametype" ) );

	// what follows is more likely to crash in turn, so the most useful
	// parts come first
#ifdef HAVE_BACKTRACE
	if( trace )
		Sys_WriteBacktrace( f );
#endif

	Sys_CrashPrintf( f, "\nConsole:\n" );
	while( ( size = CON_LogRead( buffer, sizeof( buffer ) ) ) > 0 )
	{
		if( write( f, buffer, size ) != size )
			break;
	}

	close( f );
	return path;
}

/*
==================
Sys_PruneCrashLogs

Removes the crash logs that are too old to be of use
==================
*/
void Sys_PruneCrashLogs( void )
{
	const char *dir = Sys_CrashLogDir( );
	struct dirent *entry;
	DIR *d;

	if( !dir || !( d = opendir( dir ) ) )
		return;

	while( ( entry = readdir( d ) ) != NULL )
	{
		char path[ MAX_OSPATH ];
		struct stat st;

		if( Q_strncmp( entry->d_name, CRASH_LOG_PREFIX, strlen( CRASH_LOG_PREFIX ) ) )
			continue;

		Com_sprintf( path, sizeof( path ), "%s/%s", dir, entry->d_name );
		if( !stat( path, &st ) && S_ISREG( st.st_mode ) &&
			difftime( time( NULL ), st.st_mtime ) > CRASH_LOG_DAYS * 24.0 * 60 * 60 )
			unlink( path );
	}

	closedir( d );
}

#ifndef __EMSCRIPTEN__
/*
==================
Sys_DumpCore

Lets a copy of the process die of the signal, for the system's crash handler
to report, while this one goes on to tell the other players and to restore the
screen. Returns qtrue in the copy, which dies once the signal handler returns:
that way the dump has the game right where it crashed.
==================
*/
static qboolean Sys_DumpCore( int sig )
{
	sigset_t set;
	int i;

#ifdef __linux__
	// fork() waits for the locks of malloc, which we may have crashed in
	if( syscall( SYS_clone, SIGCHLD, 0, 0, 0, 0 ) != 0 )
		return qfalse;
#else
	if( fork( ) != 0 )
		return qfalse;
#endif

	// don't hold on to the server's port and the connection to the display
	for( i = 3; i < 1024; i++ )
		close( i );

	signal( sig, SIG_DFL );
	sigemptyset( &set );
	sigaddset( &set, sig );
	sigprocmask( SIG_BLOCK, &set, NULL );
	kill( getpid( ), sig );
	return qtrue;
}

/*
==================
Sys_CrashHandler
==================
*/
static void Sys_CrashHandler( int sig, siginfo_t *info, void *context )
{
	static volatile sig_atomic_t crashed = 0;

	// a crash in here goes straight to Sys_SigHandler
	if( !crashed )
	{
		char reason[ 128 ];
		const char *path;

		crashed = 1;

		if( Sys_DumpCore( sig ) )
			return;

		// whatever hangs from here on, don't leave a frozen game behind
		signal( SIGALRM, SIG_DFL );
		alarm( 10 );

		Com_sprintf( reason, sizeof( reason ), "Crashed with signal %d (%s), code %d, address %p",
			sig, sig == SIGSEGV ? "SIGSEGV" : sig == SIGABRT ? "SIGABRT" : sig == SIGBUS ? "SIGBUS" :
			sig == SIGFPE ? "SIGFPE" : sig == SIGILL ? "SIGILL" : "SIGTRAP",
			info->si_code, info->si_addr );
		path = Sys_WriteCrashLog( reason, qtrue );
		fprintf( stderr, "%s\nCrash log: %s\n", reason, path ? path : "could not be written" );
	}

	Sys_SigHandler( sig );
}
#endif

/*
==================
Sys_InitCrashHandler
==================
*/
void Sys_InitCrashHandler( void )
{
#ifndef __EMSCRIPTEN__
	// a stack overflow leaves no room to handle it on the stack itself
	static char stack[ 1024 * 1024 ];
	static const int signals[] = { SIGILL, SIGFPE, SIGSEGV, SIGBUS, SIGABRT, SIGTRAP };
	struct sigaction action;
	stack_t altStack;
	int i;

#ifdef HAVE_BACKTRACE
	// the first call loads a library, which is not for a crash handler to do
	void *frame;
	backtrace( &frame, 1 );
#endif

	Com_Memset( &altStack, 0, sizeof( altStack ) );
	altStack.ss_sp = stack;
	altStack.ss_size = sizeof( stack );
	sigaltstack( &altStack, NULL );

	Com_Memset( &action, 0, sizeof( action ) );
	action.sa_sigaction = Sys_CrashHandler;
	// without SA_NODEFER a crash in the handler would kill us on the spot
	action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
	sigemptyset( &action.sa_mask );
	for( i = 0; i < ARRAY_LEN( signals ); i++ )
		sigaction( signals[ i ], &action, NULL );
#endif
}
