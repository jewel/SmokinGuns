/*
===========================================================================
Where a player can go on a map, worked out from the map itself; see ai_nav.c

Released under the GNU General Public License, version 2 or later.
===========================================================================
*/

// ways to get from one node to the next
enum {
	NAV_WALK,
	NAV_JUMP,			// up a ledge
	NAV_DROP,			// down one, or a fall
	NAV_CLIMB,			// up a ladder
	NAV_DESCEND,		// down one
};

#define NAV_FAR		65535	// no way, as a time
#define NAV_MAX_NODES	180000
#define NAV_MAX_ENTS	254		// doors and breakables

// kept small, as searching is mostly waiting for memory
typedef struct {
	unsigned int	to : 20;
	unsigned int	type : 4;
	unsigned int	dir : 2;	// of a ladder: 0-3 for +x +y -x -y
	unsigned int	needs : 1;	// the entity below is the floor; else it's in the way
	unsigned short	cost;		// hundredths of a second
	byte			ent;		// index + 1 of the door or breakable it depends on
} navEdge_t;

// a node the search starts from and what it costs to begin with
typedef struct {
	int		node;
	int		cost;
} navGoal_t;

qboolean	Nav_Init( void );		// once the map's entities are in place; false when it can't
qboolean	Nav_Valid( void );
int			Nav_NumNodes( void );
void		Nav_NodeOrigin( int node, vec3_t out );
int			Nav_NodeAt( const vec3_t origin, int passent );
int			Nav_NodesInBox( const vec3_t mins, const vec3_t maxs, int *list, int max );
int			Nav_Edges( int node, const navEdge_t **edges );
int			Nav_EdgeCost( const navEdge_t *edge, int dynamite );
int			Nav_EdgeEntity( const navEdge_t *edge );
int			Nav_ShootTime( int entnum );
// time to get to the nearest goal from everywhere, or from the goals to
// everywhere; dynamite: cost of getting through a door that takes
// dynamite, NAV_FAR for not at all. until: stop past this time.
void		Nav_Fill( unsigned short *time, const navGoal_t *goals, int numGoals, qboolean from, int dynamite, int until );
// has one gone over the whole map this frame? Then others had better wait.
qboolean	Nav_Busy( void );
// keep the next fills from going within radius of a place; NULL to forget it
void		Nav_Avoid( const vec3_t at, float radius );
// the same for where a player this wide to each side would be in an entity
void		Nav_AvoidEntity( int entnum, float space );
qboolean	Nav_Avoided( int node );
// and from going where, by these times, there's no way out from; NULL for any way
void		Nav_NoDeadEnds( const unsigned short *out );
// makes the next fills count this much more for each node; NULL for no more
void		Nav_Bias( const byte *extra );
// next edge on the way from node, going by times to get to the goals
const navEdge_t	*Nav_Next( const unsigned short *time, int node, int dynamite );
// nodes from the start of a fill to node, for times from the goals; returns how many
int			Nav_PathTo( const unsigned short *time, int node, int dynamite, int *path, int max );
const navEdge_t	*Nav_EdgeBetween( int a, int b );
qboolean	Nav_Hurts( const vec3_t p );	// would a player there touch something that kills?
qboolean	Nav_Deep( const vec3_t p );	// too deep to walk for a player standing there?
qboolean	Nav_Risky( int node );			// by a drop that kills
int			Nav_HatchAt( const vec3_t p );	// the trapdoor a player there is over, or ENTITYNUM_NONE
// can a player walk straight from a to b, staying on nodes?
qboolean	Nav_Straight( const vec3_t a, const vec3_t b, int passent );
int			Nav_EntityStamp( void );	// changes with the doors and breakables
int			Nav_NumEnts( void );
int			Nav_Ent( int n );
void		Nav_Bake( const byte *extra, int numExtra );	// writes maps/<map>.nav
int			Nav_Extra( const byte **extra );

// ai_rob.c: where the gold can be picked up from, and the ways out
int			Rob_VaultGoals( int vault, const navGoal_t **goals, int *num );	// returns the gold's entity
int			Rob_Escapes( const navGoal_t **goals );
