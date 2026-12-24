/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#include "qcommon.h"
#include "redblack.h"
#include "cl_votecore.h"

#include <sys/types.h>
#include <sys/stat.h>
#ifdef _WIN32
#define stat _stati64 // MH: present in msvcrt.dll
#endif
/*
=============================================================================

QUAKE FILESYSTEM

=============================================================================
*/

//
// in memory
//

typedef struct
{
	union filehandle_type
	{
		FILE			*handle;
#ifdef _unz_H
		unzFile			*zhandle;
#endif
	} h;
	uint32			length;
	uint32			refcount;
} fshandle_t;

typedef struct
{
	char			name[56];
	uint32			filepos;
	uint32			filelen;
} packfile_t;

typedef struct
{
	uint32			offset;
} zpackfile_t;

typedef enum
{
	PAK_QUAKE,
	PAK_ZIP,
} packtype_t;

typedef struct pack_s
{
	char			filename[MAX_OSPATH];
	union packhandle_type
	{
		FILE			*handle;
#ifdef _unz_H
		unzFile			*zhandle;
#endif
	} h;
	int				numfiles;
	//packfile_t		*files;
	struct rbtree	*rb;
	packtype_t		type;
} pack_t;

char	fs_gamedir[MAX_OSPATH];
cvar_t	*fs_basedir;
cvar_t	*fs_gamedirvar;
cvar_t	*fs_cache;
cvar_t	*fs_noextern;

typedef struct filelink_s
{
	struct filelink_s	*next;
	char	*from;
	int		fromlength;
	char	*to;
} filelink_t;

static filelink_t	*fs_links;

typedef struct searchpath_s
{
	char	filename[MAX_OSPATH];
	pack_t	*pack;		// only one of filename / pack will be used
	int		gamedir_rank;
	struct searchpath_s *next;
} searchpath_t;

static searchpath_t	*fs_searchpaths;
static searchpath_t	*fs_base_searchpaths;	// without gamedirs
static int			fs_next_gamedir_rank;

static const char *current_filename;

const char *lastpakfile;	// MH: PAK that last opened file is from (if any)

#define MAX_FS_PACKDIRS 32
static char	fs_packdirs[MAX_FS_PACKDIRS][64];
static int	fs_num_packdirs;
static char	fs_modstack_str[512];
static char	fs_mounted_packdirs[512];

static qboolean FS_IsLooseBspPath (const char *filename)
{
	size_t len;
	if (!filename)
		return false;
	len = strlen (filename);
	return (len > 9
		&& !Q_strncasecmp (filename, "maps/", 5)
		&& !Q_stricmp (filename + len - 4, ".bsp")) ? true : false;
}

/*

All of Quake's data access is through a hierchal file system, but the contents of
the file system can be transparently merged from several sources.

The "base directory" is the path to the directory holding the quake.exe and all game
directories.  The sys_* files pass this to host_init in quakeparms_t->basedir.  This
can be overridden with the "-basedir" command line parm to allow code debugging in a
different directory.  The base directory is only used during filesystem initialization.

The "game directory" is the first tree on the search path and directory that all
generated files (savegames, screenshots, demos, config files) will be saved to. 
This can be overridden with the "-game" command line parameter.  The game directory
can never be changed while quake is executing.  This is a precacution against having a
malicious server instruct clients to write files over areas they shouldn't.

*/


/*
================
FS_filelength
================
*/
static int FS_filelength (FILE *f)
{
//	int		pos;
	int		end;

	//pos = ftell (f);
	fseek (f, 0, SEEK_END);
	end = ftell (f);
	rewind (f);
	//fseek (f, pos, SEEK_SET);

	return end;
}

/*
============
FS_CreatePath

Creates any directories needed to store the given filename
============
*/
void	FS_CreatePath (char *path)
{
	char	*ofs;

	for (ofs = path+1 ; *ofs ; ofs++)
	{
		if (*ofs == '/')
		{	// create the directory
			*ofs = 0;
			Sys_Mkdir (path);
			*ofs = '/';
		}
	}
}


/*
==============
FS_FCloseFile

For some reason, other dll's can't just call fclose()
on files returned by FS_FOpenFile...
==============
*/
void EXPORT FS_FCloseFile (FILE *f)
{
	fclose (f);
}


// RAFAEL
/*
	Developer_searchpath
*/
int	Developer_searchpath (void)
{
	searchpath_t	*search;
	

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		if (strstr (search->filename, "xatrix"))
			return 1;

		if (strstr (search->filename, "rogue"))
			return 2;
/*
		start = strchr (search->filename, ch);

		if (start == NULL)
			continue;

		if (strcmp (start ,"xatrix") == 0)
			return (1);
*/
	}
	return (0);

}

#define BTREE_SEARCH 1
//#define HASH_CACHE 1
//#define MAGIC_BTREE 1

#if HASH_CACHE || MAGIC_BTREE
uint32 hashify (char *S)
{
  uint32 hash_PeRlHaSh = 0;
  char c;
  while (*S) {
	  c = fast_tolower(*S++);
	  hash_PeRlHaSh = hash_PeRlHaSh * 33 + (c);
  }
  return hash_PeRlHaSh + (hash_PeRlHaSh >> 5);
}
#endif

typedef struct fscache_s fscache_t;

struct fscache_s
{
	char		filename[MAX_QPATH];
	char		filepath[MAX_OSPATH];
	uint32		filelen;
	uint32		fileseek;
	pack_t		*pak;
#ifdef HASH_CACHE
	fscache_t	*next;
	uint32		hash;
#endif
};

static struct rbtree *rb;

#ifdef MAGIC_BTREE
static int _compare(const void *pa, const void *pb)
{
	if ((int *)pa > (int *)pb)
		return 1;
	else if ((int *)pa < (int *)pb)
		return -1;
	return 0;
}
#endif

void FS_InitCache (void)
{
#ifdef MAGIC_BTREE
	rb = rbinit (_compare, 1);
#else
#ifdef LINUX
	rb = rbinit ((int (EXPORT *)(const void *, const void *))strcmp, 0);
#else
	rb = rbinit ((int (EXPORT *)(const void *, const void *))Q_stricmp, 0);
#endif
#endif

	if (!rb)
		Com_Error (ERR_FATAL, "FS_InitCache: rbinit failed"); 
}

#ifdef HASH_CACHE
static fscache_t fscache;
#endif

static void RB_Purge (const struct rbtree *r)
{
	RBLIST *rblist;
	const void *val;
	void *data;
	void *ptr;

	if ((rblist=rbopenlist(rb)))
	{
		while((val=rbreadlist(rblist)))
		{
			data = rbfind (val, rb);
			ptr = *(void **)data;
			rbdelete (val, rb);

			if (ptr)
				Z_Free (ptr);
		}
	}

	rbcloselist(rblist);
	rbdestroy (rb);

	FS_InitCache();
}

void FS_FlushCache (void)
{
#ifdef HASH_CACHE
	fscache_t *last = NULL, *temp;

	temp = &fscache;
	temp = temp->next;

	if (temp) {
		while (temp->next) {
			last = temp->next;
			Z_Free (temp);
			temp = last;
		}

		fscache.next = NULL;

		Z_Free (temp);
	}

	memset (&fscache, 0, sizeof(fscache));
#endif
	RB_Purge (rb);
}

static void FS_Stats_f (void)
{
#if BTREE_SEARCH || MAGIC_BTREE
	int			i;
	int			j;
	int			k;
	const void	*val;
#endif
#ifdef HASH_CACHE
	fscache_t *temp;
#endif

#if BTREE_SEARCH || MAGIC_BTREE
	i = 0;
	j = 1;
	k = 1;

	for(val=rblookup(RB_LUFIRST, NULL, rb); val!=NULL; val=rblookup(RB_LUNEXT, val, rb))
		i++;

	while (j < i)
	{
		k++;
		j <<= 1;
	}
	Com_Printf ("%d entries in binary search tree cache (est. height %d).\n", LOG_GENERAL, i, k);
#endif

#ifdef HASH_CACHE
	temp = &fscache;
	temp = temp->next;

	i = 0;

	if (temp)
	{
		while (temp->next)
		{
			i++;
			temp = temp->next;
		}
	}

	Com_Printf ("%d entries in linked list hash cache.\n", LOG_GENERAL, i);
#endif
}

#if BTREE_SEARCH
static void FS_AddToCache (const char *path, uint32 filelen, uint32 fileseek, const char *filename, pack_t *pak)
{
	void		**newitem;
	fscache_t	*cache;

	if (!q2_initialized)
		return;

	cache = Z_TagMalloc (sizeof(fscache_t), TAGMALLOC_FSCACHE);
	cache->filelen = filelen;
	cache->fileseek = fileseek;
	cache->pak = pak;

	if (path)
		strncpy (cache->filepath, path, sizeof(cache->filepath)-1);
	else
		cache->filepath[0] = 0;

	strncpy (cache->filename, filename, sizeof(cache->filename)-1);

	newitem = rbsearch (cache->filename, rb);
	*newitem = cache;
}
#endif

#if MAGIC_BTREE

typedef struct magic_s
{
	struct magic_s	*next;
	fscache_t		*entry;
} magic_t;

static void FS_AddToCache (char *path, uint32 filelen, uint32 fileseek, char *filename, uint32 hash)
{
	void		**newitem;
	fscache_t	*cache;
	magic_t		*magic;

	cache = Z_TagMalloc (sizeof(fscache_t), TAGMALLOC_FSCACHE);
	cache->filelen = filelen;
	cache->fileseek = fileseek;

	if (path)
		strncpy (cache->filepath, path, sizeof(cache->filepath)-1);
	else
		cache->filepath[0] = 0;

	strncpy (cache->filename, filename, sizeof(cache->filename)-1);

	newitem = rbfind ((void *)hash, rb);
	if (newitem)
	{
		magic = *(magic_t **)newitem;
		while (magic->next)
			magic = magic->next;
		magic->next = Z_TagMalloc (sizeof(magic_t), TAGMALLOC_FSCACHE);
		magic = magic->next;
		magic->entry = cache;
		magic->next = NULL;
	}
	else
	{
		newitem = rbsearch ((void *)hash, rb);
		magic = Z_TagMalloc (sizeof(magic_t), TAGMALLOC_FSCACHE);
		magic->entry = cache;
		magic->next = NULL;
		*newitem = magic;
	}
}
#endif

#if HASH_CACHE
static void FS_AddToCache (uint32 hash, char *path, uint32 filelen, uint32 fileseek, fscache_t *cache, char *filename)
{
	cache->next = Z_TagMalloc (sizeof(fscache_t), TAGMALLOC_FSCACHE);
	cache = cache->next;
	cache->filelen = filelen;
	cache->hash = hash;
	cache->next = NULL;
	cache->fileseek = fileseek;

	if (path)
		strncpy (cache->filepath, path, sizeof(cache->filepath)-1);
	else
		cache->filepath[0] = 0;

	strncpy (cache->filename, filename, sizeof(cache->filename)-1);
}
#endif

void FS_WhereIs_f (void)
{
	char			*filename;
	searchpath_t	*search;
	pack_t			*pak;
	filelink_t		*link;
	char			netpath[MAX_OSPATH];
	char			lowered[MAX_QPATH];

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Purpose: Find where a file is being loaded from on the filesystem.\n"
					"Syntax : whereis <path>\n"
#if KINGPIN
					"Example: whereis maps/kpdm1.bsp\n", LOG_GENERAL);
#else
					"Example: whereis maps/q2dm1.bsp\n", LOG_GENERAL);
#endif
		return;
	}

	filename = Cmd_Argv(1);

	// check for links firstal
	if (!fs_noextern->intvalue)
	{
		for (link = fs_links ; link ; link=link->next)
		{
			if (!strncmp (filename, link->from, link->fromlength))
			{
				int	len;
				Com_sprintf (netpath, sizeof(netpath), "%s%s",link->to, filename+link->fromlength);
				len = Sys_FileLength (netpath);
				if (len != -1)
				{
					Com_Printf ("%s is found on disk as %s (using linkpath), %d bytes.\n", LOG_GENERAL, Cmd_Argv(1), netpath, len);
				}
				else
				{
					Com_Printf ("%s is not found.\n", LOG_GENERAL, Cmd_Argv(1));
				}
				return;
			}
		}
	}

	Q_strncpy (lowered, filename, sizeof(lowered)-1);
	fast_strlwr (lowered);

	{
		qboolean prefer_loose_bsp = FS_IsLooseBspPath (filename);
		for (search = fs_searchpaths ; search ; search = search->next)
		{
			if (prefer_loose_bsp && search->pack && !fs_noextern->intvalue)
			{
				searchpath_t *s2;
				for (s2 = search->next ; s2 && s2->gamedir_rank == search->gamedir_rank ; s2 = s2->next)
				{
					int filelen;
					if (s2->pack)
						continue;
					Com_sprintf (netpath, sizeof(netpath), "%s/%s", s2->filename, filename);
					filelen = Sys_FileLength (netpath);
					if (filelen != -1)
					{
						Com_Printf ("%s is found on disk as %s (loose map override), %d bytes.\n", LOG_GENERAL, Cmd_Argv(1), netpath, filelen);
						return;
					}
				}
			}
			// is the element a pak file?
			if (search->pack)
			{
				packfile_t	*entry;

				//r1: optimized btree search
				pak = search->pack;

				entry = rbfind (lowered, pak->rb);

				if (entry)
				{
					entry = *(packfile_t **)entry;
					Com_Printf ("%s is found in pakfile %s as %s, %d bytes.\n", LOG_GENERAL, Cmd_Argv(1), pak->filename, entry->name, entry->filelen);
					return;
				}
			}
			else if (!fs_noextern->intvalue)
			{
				int filelen;
				// check a file in the directory tree
				
				Com_sprintf (netpath, sizeof(netpath), "%s/%s",search->filename, filename);

				filelen = Sys_FileLength (netpath);
				if (filelen == -1)
					continue;

				Com_Printf ("%s is found on disk as %s, %d bytes.\n", LOG_GENERAL, Cmd_Argv(1), netpath, filelen);
				return;
			}
		}
	}

	Com_Printf ("%s is not found.\n", LOG_GENERAL, Cmd_Argv(1));
}

/*
===========
FS_FOpenFile

Finds the file in the search path.
returns filesize and an open FILE *
Used for streaming data out of either a pak file or
a seperate file.
===========
*/

int EXPORT FS_FOpenFile (const char *filename, FILE **file, handlestyle_t openHandle, qboolean *closeHandle)
{
	fscache_t		*cache;
	searchpath_t	*search;
	pack_t			*pak;
	filelink_t		*link;
	char			netpath[MAX_OSPATH];
	char			lowered[MAX_QPATH];

#if KINGPIN
	lastpakfile = NULL;
#endif

	// check for links firstal
	if (!fs_noextern->intvalue)
	{
		for (link = fs_links ; link ; link=link->next)
		{
			if (!strncmp (filename, link->from, link->fromlength))
			{
				Com_sprintf (netpath, sizeof(netpath), "%s%s",link->to, filename+link->fromlength);
				if (openHandle != HANDLE_NONE)
				{
					*file = fopen (netpath, "rb");
					if (*file)
					{	
						Com_DPrintf ("link file: %s\n",netpath);
						*closeHandle = true;
						return FS_filelength (*file);
					}
					return -1;
				}
				else
				{
					return Sys_FileLength (netpath);
				}
			}
		}
	}

#ifdef BTREE_SEARCH
	cache = rbfind (filename, rb);
	if (cache)
	{
		cache = *(fscache_t **)cache;
		if (cache->filepath[0] == 0)
		{
			*file = NULL;
			return -1;
		}
#ifdef _DEBUG
		Com_DPrintf ("File '%s' found in cache: %s\n", filename, cache->filepath);
#endif
		if (openHandle != HANDLE_NONE)
		{
			if (cache->pak)
			{
				if (openHandle == HANDLE_DUPE)
				{
					*file = fopen (cache->pak->filename, "rb");
					if (!*file)
					{
						Com_Printf ("WARNING: Cached pak '%s' failed to open! Did you delete it?\n", LOG_WARNING|LOG_GENERAL, cache->pak->filename);
						rbdelete (filename, rb);
						return -1;
					}
					*closeHandle = true;
				}
				else
				{
					*file = cache->pak->h.handle;
					*closeHandle = false;
				}
			}
			else
			{
				*file = fopen (cache->filepath, "rb");
				if (!*file)
				{
					Com_Printf ("WARNING: Cached file '%s' failed to open! Did you delete it?\n", LOG_WARNING|LOG_GENERAL, cache->filepath);
					rbdelete (filename, rb);
					return -1;
				}
					//Com_Error (ERR_FATAL, "Couldn't open %s (cached)", cache->filepath);	

				*closeHandle = true;
			}
			if (cache->fileseek && fseek (*file, cache->fileseek, SEEK_SET))
				Com_Error (ERR_FATAL, "Couldn't seek to offset %u in %s (cached)", cache->fileseek, cache->filepath);
		}

#if KINGPIN
		if (cache->pak)
			lastpakfile = cache->pak->filename;
#endif

		return cache->filelen;
	}

#elif HASH_CACHE
	hash = hashify (filename);

	cache = &fscache;

	while (cache->next)
	{ 
		cache = cache->next;
		if (cache->hash == hash && !Q_stricmp (cache->filename, filename))
		{
			Com_Printf (" (cached) ", LOG_GENERAL);
			if (cache->filepath[0] == 0)
			{
				*file = NULL;
				return -1;
			}
			*file = fopen (cache->filepath, "rb");
			if (!*file)
				Com_Error (ERR_FATAL, "Couldn't open %s", cache->filepath);	
			fseek (*file, cache->fileseek, SEEK_SET);
			return cache->filelen;
		}
	}
#elif MAGIC_BTREE
	{
		magic_t *magic;

		hash = hashify (filename);

		magic = rbfind ((void *)hash, rb);
		if (magic)
		{
			magic = *(magic_t **)magic;

			do
			{
				cache = magic->entry;
				if (!Q_stricmp (cache->filename, filename))
				{
					if (cache->filepath[0] == 0)
					{
						*file = NULL;
						return -1;
					}
					*file = fopen (cache->filepath, "rb");
					if (!*file)
						Com_Error (ERR_FATAL, "Couldn't open %s", cache->filepath);	
					fseek (*file, cache->fileseek, SEEK_SET);
					return cache->filelen;
				}

				magic = magic->next;
			} while (magic);
		}
	}
#endif

#ifdef _DEBUG
	Com_DPrintf ("File '%s' not found in cache, searching fs_searchpaths\n", filename);
#endif

	Q_strncpy (lowered, filename, sizeof(lowered)-1);
	fast_strlwr (lowered);

	{
		qboolean prefer_loose_bsp = FS_IsLooseBspPath (filename);
		for (search = fs_searchpaths ; search ; search = search->next)
		{
			if (prefer_loose_bsp && search->pack && !fs_noextern->intvalue)
			{
				/* Prefer a loose maps/*.bsp at the same gamedir_rank before falling back to a .pak copy
				 * (matches KPX client cl_redownload override order, avoiding checksum mismatch loops). */
				searchpath_t *s2;
				for (s2 = search->next ; s2 && s2->gamedir_rank == search->gamedir_rank ; s2 = s2->next)
				{
					struct stat statInfo;
					int filelen;
					if (s2->pack)
						continue;
					Com_sprintf (netpath, sizeof(netpath), "%s/%s", s2->filename, filename);
					if (openHandle == HANDLE_NONE)
					{
						filelen = Sys_FileLength (netpath);
						if (filelen != -1)
						{
							if (fs_cache->intvalue & 4)
								FS_AddToCache (netpath, filelen, 0, filename, NULL);
							return filelen;
						}
						continue;
					}
					if (stat (netpath, &statInfo) || (statInfo.st_mode & S_IFDIR))
						continue;
					*file = fopen (netpath, "rb");
					if (!*file)
						continue;
					*closeHandle = true;
					Com_DPrintf ("FindFile (loose map override): %s\n", netpath);
					filelen = FS_filelength (*file);
					if (fs_cache->intvalue & 4)
						FS_AddToCache (netpath, filelen, 0, filename, NULL);
					return filelen;
				}
			}

			// is the element a pak file?
			if (search->pack)
		{
//			char		*lower;
			packfile_t	*entry;

			//r1: optimized btree search
			pak = search->pack;

			if (pak->type == PAK_QUAKE)
			{
				entry = rbfind (lowered, pak->rb);

				if (entry)
				{
					entry = *(packfile_t **)entry;

	#ifdef _DEBUG
					Com_DPrintf ("File '%s' found in %s, (%s)\n", filename, pak->filename, entry->name);
	#endif
					if (openHandle != HANDLE_NONE)
					{
						//*file = fopen (pak->filename, "rb");
						if (openHandle == HANDLE_DUPE)
						{
							*file = fopen (pak->filename, "rb");
							*closeHandle = true;	
						}
						else
						{
							*file = pak->h.handle;
							*closeHandle = false;
						}
						//if (!*file)
						//	Com_Error (ERR_FATAL, "Couldn't reopen pak file %s", pak->filename);	

						if (fseek (*file, entry->filepos, SEEK_SET))
							Com_Error (ERR_FATAL, "Couldn't seek to offset %u for %s in %s", entry->filepos, entry->name, pak->filename);
					}

					if (fs_cache->intvalue & 1)
					{
	#if BTREE_SEARCH
						FS_AddToCache (pak->filename, entry->filelen, entry->filepos, filename, pak);
	#elif HASH_CACHE
						FS_AddToCache (hash, pak->filename, entry->filelen, entry->filepos, cache, filename);
	#elif MAGIC_BTREE
						FS_AddToCache (pak->filename, entry->filelen, entry->filepos, filename, hash);
	#endif
					}

#if KINGPIN
					lastpakfile = pak->filename;
#endif

					return entry->filelen;
				}
			}
		}
		else if (!fs_noextern->intvalue)
		{
			struct stat	statInfo;
			int filelen;
			// check a file in the directory tree
			
			Com_sprintf (netpath, sizeof(netpath), "%s/%s",search->filename, filename);

			if (openHandle == HANDLE_NONE)
			{
				filelen = Sys_FileLength (netpath);
				if (filelen == -1)
					continue;
				
				if (fs_cache->intvalue & 4)
					FS_AddToCache (netpath, filelen, 0, filename, NULL);

				return filelen;
			}

			//fix for moronic implementations that allow fopen (FILE OPEN) to open a directory
			//(this means you linux and krew)
			if (stat (netpath, &statInfo))
				continue;

			if (statInfo.st_mode & S_IFDIR)
			{
				Com_Printf ("WARNING: Tried to open a directory as a file: %s\n", LOG_WARNING, netpath);
				continue;
			}

			*file = fopen (netpath, "rb");

			if (!*file)
				continue;

			*closeHandle = true;
			
			Com_DPrintf ("FindFile: %s\n",netpath);

			filelen = FS_filelength (*file);
			if (fs_cache->intvalue & 4)
			{
#if BTREE_SEARCH
				FS_AddToCache (netpath, filelen, 0, filename, NULL);
#elif HASH_CACHE
				FS_AddToCache (hash, netpath, filelen, 0, cache, filename);
#elif MAGIC_BTREE
				FS_AddToCache (netpath, filelen, 0, filename, hash);
#endif
			}
			return filelen;
		}
		
		}
	}
	
	// MH: don't bother log failed file existence/length checks
	if (openHandle != HANDLE_NONE)
		Com_DPrintf ("FindFile: can't find %s\n", filename);

	if (fs_cache->intvalue & 2)
	{
#if BTREE_SEARCH
		FS_AddToCache (NULL, 0, 0, filename, NULL);
#elif HASH_CACHE
		FS_AddToCache (hash, NULL, 0, 0, cache, filename);
#elif MAGIC_BTREE
		FS_AddToCache (NULL, 0, 0, filename, hash);
#endif
	}
	
	*file = NULL;
	return -1;
}

/*
=================
FS_ReadFile

Properly handles partial reads
=================
*/
#ifdef CD_AUDIO
#include "../client/cdaudio.h"
#endif

#define	MAX_READ	0x40000		// read in blocks of 64k
								// r1: bumped to 256k.
void EXPORT FS_Read (void *buffer, int len, FILE *f)
{
	int		block, remaining;
	size_t	read;
	byte	*buf;
#ifdef CD_AUDIO
	int		tries = 0;
#endif

	Q_assert (len != 0);

	buf = (byte *)buffer;

	// read in chunks for progress bar
	remaining = len;

	while (remaining)
	{
		block = remaining;
		if (block > MAX_READ)
			block = MAX_READ;

		read = fread (buf, block, 1, f);
		if (read == 0)
		{
			// we might have been trying to read from a CD
#ifdef CD_AUDIO
			if (!tries)
			{
				tries = 1;
				CDAudio_Stop();
			}
			else
#endif
			{
				if (ferror (f))
				{
					Com_Error (ERR_FATAL, "FS_Read(%d): Read error on '%s'. Did you forget to empty the filesystem cache after modifying a file?", len, current_filename);
				}
				else
				{
					Com_Printf ("WARNING: Incomplete read of %d bytes from '%s'. Did you forget to empty the filesystem cache after modifying a file?\n", LOG_WARNING, len, current_filename);
					return;
				}
			}
		}

		// do some progress bar thing here...

		remaining -= block;
		buf += block;
	}
}

/*
============
FS_LoadFile

Filename are reletive to the quake search path
a null buffer will just return the file length without loading
============
*/
int EXPORT FS_LoadFile (const char *path, void /*@out@*/ /*@null@*/**buffer)
{
	FILE		*h;
	byte		*buf;
	int			len;
	qboolean	closeHandle;
	// look for it in the filesystem or pack files
	//START_PERFORMANCE_TIMER;
	//Com_Printf ("%s... ", path);
	len = FS_FOpenFile (path, &h, buffer ? HANDLE_OPEN : HANDLE_NONE, &closeHandle);
	//STOP_PERFORMANCE_TIMER;

	//Com_Printf ("TOTAL SO FAR: %.5f\n", totalTime);

	if (len == -1)
	{
		if (buffer)
			*buffer = NULL;
		return -1;
	}
	
	if (!buffer)
		return len;

	if (!len)
	{
		if (closeHandle)
			fclose (h);
		Com_Printf ("WARNING: 0 byte file: %s\n", LOG_GENERAL|LOG_WARNING, path);
		*buffer = CopyString ("", TAGMALLOC_FSLOADFILE);
		return 0;
	}

	buf = Z_TagMalloc(len, TAGMALLOC_FSLOADFILE);
	*buffer = buf;
	current_filename = path;
	FS_Read (buf, len, h);
	current_filename = "unknown";

	if (closeHandle)
		fclose (h);

	return len;
}


/*
=============
FS_FreeFile
=============
*/
void EXPORT FS_FreeFile (void *buffer)
{
	Z_Free (buffer);
}

/*
=================
FS_LoadPackFile

Takes an explicit (not game tree related) path to a pak file.

Loads the header and directory, adding the files at the beginning
of the list so they override previous pack files.
=================
*/
static pack_t /*@null@*/ *FS_LoadPackFile (const char *packfile, const char *ext)
{
	
	int				i;
	void			**newitem;
	pack_t			*pack = NULL;
	packfile_t		*info;

	if (!strcmp (ext, "pak"))
	{
		unsigned		pakLen;
		int				numpackfiles;
		FILE			*packhandle;
		dpackheader_t	header;

		packhandle = fopen(packfile, "rb");

		if (!packhandle)
			return NULL;

		fseek (packhandle, 0, SEEK_END);
		pakLen = ftell (packhandle);
		rewind (packhandle);

		if (fread (&header, sizeof(header), 1, packhandle) != 1)
			Com_Error (ERR_FATAL, "FS_LoadPackFile: Couldn't read pak header from %s", packfile);

		if (LittleLong(header.ident) != IDPAKHEADER)
			Com_Error (ERR_FATAL, "FS_LoadPackFile: %s is not a valid pak file.", packfile);
		
	#if YOU_HAVE_A_BROKEN_COMPUTER
		header.dirofs = LittleLong (header.dirofs);
		header.dirlen = LittleLong (header.dirlen);
	#endif

		if (header.dirlen % sizeof(packfile_t))
			Com_Error (ERR_FATAL, "FS_LoadPackFile: Bad pak file %s (directory length %u is not a multiple of %d)", packfile, header.dirlen, (int)sizeof(packfile_t));

		numpackfiles = header.dirlen / sizeof(packfile_t);

		if (numpackfiles > MAX_FILES_IN_PACK)
			//Com_Error (ERR_FATAL, "FS_LoadPackFile: packfile %s has %i files (max allowed %d)", packfile, numpackfiles, MAX_FILES_IN_PACK);
			Com_Printf ("WARNING: Pak file %s has %i files (max allowed %d) - may not be compatible with other clients\n", LOG_GENERAL, packfile, numpackfiles, MAX_FILES_IN_PACK);

		if (!numpackfiles)
		{
			fclose (packhandle);
			Com_Printf ("WARNING: Empty packfile %s\n", LOG_GENERAL|LOG_WARNING, packfile);
			return NULL;
		}

		//newfiles = Z_TagMalloc (numpackfiles * sizeof(packfile_t), TAGMALLOC_FSLOADPAK);
		info = Z_TagMalloc (numpackfiles * sizeof(packfile_t), TAGMALLOC_FSLOADPAK);

		if (fseek (packhandle, header.dirofs, SEEK_SET))
			Com_Error (ERR_FATAL, "FS_LoadPackFile: fseek() to offset %u in %s failed. Pak file is possibly corrupt.", header.dirofs, packfile);

		if ((int)fread (info, 1, header.dirlen, packhandle) != header.dirlen)
			Com_Error (ERR_FATAL, "FS_LoadPackFile: Error reading packfile directory from %s (failed to read %u bytes at %u). Pak file is possibly corrupt.", packfile, header.dirofs, header.dirlen);

		pack = Z_TagMalloc (sizeof (pack_t), TAGMALLOC_FSLOADPAK);
		pack->type = PAK_QUAKE;
		pack->rb = rbinit ((int (EXPORT *)(const void *, const void *))strcmp, numpackfiles);

		//entry = Z_TagMalloc (sizeof(packfile_t) * numpackfiles, TAGMALLOC_FSLOADPAK);

		for (i=0 ; i<numpackfiles ; i++)
		{
			fast_strlwr (info[i].name);
#if YOU_HAVE_A_BROKEN_COMPUTER
			info[i].filepos = LittleLong(info[i].filepos);
			info[i].filelen = LittleLong(info[i].filelen);
#endif
			if (info[i].filepos + info[i].filelen >= pakLen)
				Com_Error (ERR_FATAL, "FS_LoadPackFile: File '%.64s' in pak file %s has illegal offset %u past end of file %u. Pak file is possibly corrupt.", MakePrintable (info[i].name, 0), packfile, info[i].filepos, pakLen);
			
			newitem = rbsearch (info[i].name, pack->rb);
			*newitem = &info[i];
		}

		Q_strncpy (pack->filename, packfile, sizeof(pack->filename)-1);

		pack->h.handle = packhandle;
		pack->numfiles = numpackfiles;

		Com_Printf ("Added packfile %s (%i files)\n", LOG_GENERAL,  packfile, numpackfiles);
	}
#ifdef _unz_H
	else if (!strcmp (ext, "pkz"))
	{
		unzFile			f;
		unz_global_info	zipinfo;
		char			zipFileName[56];
		unz_file_info	fileInfo;

		f = unzOpen (packfile);
		if (!f)
			return NULL;

		if (unzGetGlobalInfo (f, &zipinfo) != UNZ_OK)
			Com_Error (ERR_FATAL, "FS_LoadPackFile: Couldn't read .zip info from '%s'", packfile);

		info = Z_TagMalloc (zipinfo.number_entry * sizeof(*info), TAGMALLOC_FSLOADPAK);

		pack = Z_TagMalloc (sizeof (pack_t), TAGMALLOC_FSLOADPAK);
		pack->type = PAK_ZIP;
		pack->rb = rbinit ((int (EXPORT *)(const void *, const void *))strcmp, zipinfo.number_entry);

		if (unzGoToFirstFile (f) != UNZ_OK)
			Com_Error (ERR_FATAL, "FS_LoadPackFile: Couldn't seek to first .zip file in '%s'", packfile);

		zipFileName[sizeof(zipFileName)-1] = 0;
		i = 0;
		do
		{
			if (unzGetCurrentFileInfo (f, &fileInfo, zipFileName, sizeof(zipFileName)-1, NULL, 0, NULL, 0) == UNZ_OK)
			{
				//directory, ignored
				if (fileInfo.external_fa & 16)
					continue;
				strcpy (info[i].name, zipFileName);
				info[i].filepos = unzGetOffset (f);
				info[i].filelen = fileInfo.uncompressed_size;
				newitem = rbsearch (info[i].name, pack->rb);
				*newitem = &info[i];
				i++;
			}
		} while (unzGoToNextFile (f) == UNZ_OK);

		pack->h.zhandle = f;
		Com_Printf ("Added zpackfile %s (%i files)\n", LOG_GENERAL,  packfile, i);
	}
#endif
	else
	{
		Com_Error (ERR_FATAL, "FS_LoadPackFile: Unknown type %s", ext);
	}

	return pack;
}

static int EXPORT pakcmp (const void *a, const void *b)
{
	if (*(int *)a > *(int *)b)
		return 1;
	else if (*(int *)a == *(int *)b)
		return 0;
	return -1;
}

static int EXPORT filecmp (const void *a, const void *b)
{
   return strcmp (*(char**)a, *(char**)b);
}

static void FS_LoadPaks (const char *dir, const char *ext)
{
	int				i;
	int				total;
	int				totalpaks;
	size_t			pakmatchlen;

	char			pakfile[MAX_OSPATH];
	char			pakmatch[MAX_OSPATH];
	char			*s;

	char			*filenames[4096];
	int				pakfiles[1024];

	pack_t			*pak;
	searchpath_t	*search;

	//r1: load all *.pak files
	Com_sprintf (pakfile, sizeof(pakfile), "%s/*.%s", dir, ext);
	Com_sprintf (pakmatch, sizeof(pakmatch), "%s/pak", dir);
	pakmatchlen = strlen(pakmatch);

	total = 0;
	totalpaks = 0;

	if ((s = Sys_FindFirst (pakfile, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM)))
	{
		while (s)
		{
			i = (int)strlen (s);
			if (*(s+(i-4)) == '.' && !Q_stricmp (s+(i-3), ext))
			{
				if (!Q_strncasecmp (s, pakmatch, pakmatchlen))
				{
					pakfiles[totalpaks++] = atoi(s+pakmatchlen);
				}
#if !KINGPIN
				else
				{
					filenames[total++] = strdup(s);
					//filenames[total] = alloca(strlen(s)+1);
					//strcpy (filenames[total], s);
					//total++;
				}
#endif
			}

			s = Sys_FindNext (0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM);
		}
	}

	Sys_FindClose ();

	//sort for filenames designed to override earlier pak files
	qsort (filenames, total, sizeof(filenames[0]), filecmp);
	qsort (pakfiles, totalpaks, sizeof(pakfiles[0]), pakcmp);

	//r1: load pak*.pak first
	for (i = 0; i < totalpaks; i++)
	{
		Com_sprintf (pakfile, sizeof(pakfile), "%s/pak%d.%s", dir, pakfiles[i], ext);
		pak = FS_LoadPackFile (pakfile, ext);
		if (pak)
		{
			search = Z_TagMalloc (sizeof(searchpath_t), TAGMALLOC_SEARCHPATH);
			search->pack = pak;
			search->filename[0] = 0;
			search->gamedir_rank = fs_next_gamedir_rank;
			search->next = fs_searchpaths;
			fs_searchpaths = search;
		}
	}

#if !KINGPIN
	//now the rest of them
	for (i = 0; i < total; i++)
	{
		pak = FS_LoadPackFile (filenames[i], ext);
		if (pak)
		{
			search = Z_TagMalloc (sizeof(searchpath_t), TAGMALLOC_SEARCHPATH);
			search->pack = pak;
			search->filename[0] = 0;
			search->gamedir_rank = fs_next_gamedir_rank;
			search->next = fs_searchpaths;
			fs_searchpaths = search;
		}
		free (filenames[i]);
	}
#endif
}

/*
================
FS_AddGameDirectory

Sets fs_gamedir, adds the directory to the head of the path,
then loads and adds pak1.pak pak2.pak ... 
================
*/
static void FS_AddGameDirectory (const char *dir)
{
	searchpath_t	*search;

	Q_strncpy (fs_gamedir, dir, sizeof(fs_gamedir)-1);

	Com_DPrintf ("FS_AddGameDirectory: Added '%s'\n", dir);

	//
	// add the directory to the search path
	//
	fs_next_gamedir_rank++;
	search = Z_TagMalloc (sizeof(searchpath_t), TAGMALLOC_SEARCHPATH);
	strcpy (search->filename, fs_gamedir);
	search->pack = NULL;
	search->gamedir_rank = fs_next_gamedir_rank;
	search->next = fs_searchpaths;
	fs_searchpaths = search;

	//
	// add any pak files in the format pak0.pak pak1.pak, ...
	//
	
	/*for (i=0; i<64; i++)
	{
		Com_sprintf (pakfile, sizeof(pakfile), "%s/pak%i.pak", dir, i);
		pak = FS_LoadPackFile (pakfile);
		if (pak)
		{
			search = Z_TagMalloc (sizeof(searchpath_t), TAGMALLOC_SEARCHPATH);
			search->pack = pak;
			search->next = fs_searchpaths;
			fs_searchpaths = search;
		}
	}*/

	FS_LoadPaks (dir, "pak");
#ifdef _DEBUG
	FS_LoadPaks (dir, "pkz");
#endif
}

/*
============
FS_Gamedir

Called to find where to write a file (demos, savegames, etc)
============
*/
char * EXPORT FS_Gamedir (void)
{
	if (fs_gamedir[0])
		return fs_gamedir;
	else
		return BASEDIRNAME;
}

/*
============
FS_ExistsInGameDir

See if a file exists in the mod directory/paks (ignores baseq2)
============
*/
qboolean FS_ExistsInGameDir (char *filename)
{
	size_t			len;
	char			*gamedir;
	char			lowered[MAX_QPATH];
	searchpath_t	*search;
	pack_t			*pak;

	Q_strncpy (lowered, filename, sizeof(lowered)-1);
	fast_strlwr (lowered);

	gamedir = FS_Gamedir();
	len = strlen(gamedir);

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		// is the element a pak file?
		if (search->pack)
		{
			packfile_t	*entry;

			//r1: optimized btree search
			pak = search->pack;

			if (strncmp (pak->filename, gamedir, len))
				continue;

			entry = rbfind (lowered, pak->rb);

			if (entry)
				return true;
		}
		else
		{
			char	netpath[MAX_OSPATH];

			if (strncmp (search->filename, gamedir, len))
				continue;

			Com_sprintf (netpath, sizeof(netpath), "%s/%s",search->filename, filename);

			if (Sys_FileLength (netpath) != -1)
				return true;
		}
	}

	return false;
}

/*
=============
FS_ExecConfig
=============
*/
void FS_ExecConfig (const char *filename)
{
	const char	*dir;
	char		name [MAX_QPATH];

	dir = Cvar_VariableString("gamedir");
	if (dir[0])
		Com_sprintf(name, sizeof(name), "%s/%s/%s", fs_basedir->string, dir, filename); 
	else
		Com_sprintf(name, sizeof(name), "%s/%s/%s", fs_basedir->string, BASEDIRNAME, filename); 
	if (Sys_FindFirst(name, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM))
		Cbuf_AddText (va ("exec %s\n", filename));
	Sys_FindClose();
}

static void FS_LoadPaks (const char *dir, const char *ext);
static void FS_AddGameDirectory (const char *dir);

const char *FS_Basedir (void)
{
	return (fs_basedir && fs_basedir->string[0]) ? fs_basedir->string : ".";
}

qboolean FS_ModDirSafe (const char *dir)
{
	const char	*p;
	int			len = 0, slashes = 0;

	if (!dir || !dir[0])
		return false;
	for (p = dir; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		len++;
		if (len > 48)
			return false;
		if (c == '/')
		{
			slashes++;
			if (slashes > 1 || p == dir || p[1] == 0)
				return false;
			if (Q_strncasecmp(dir, "packs/", 6) != 0)
				return false;
			continue;
		}
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			  (c >= '0' && c <= '9') || c == '_' || c == '-'))
			return false;
	}
	if (strstr(dir, "..") != NULL)
		return false;
	if (!Q_stricmp(dir, BASEDIRNAME) || !Q_stricmp(dir, "packs"))
		return false;
	return true;
}

void FS_AddPackDirs (void)
{
	cvar_t		*packs;
	char		saved_gamedir[MAX_OSPATH];
	char		list[512];
	const char	*basegame;
	char		*p, *semi;
	int			i, dup;

	packs = Cvar_Get ("kp_packdirs", "", 0);
	if (!packs)
		return;
	if (!strcmp(fs_mounted_packdirs, packs->string))
		return;

	Q_strncpy(saved_gamedir, fs_gamedir, sizeof(saved_gamedir) - 1);
	saved_gamedir[sizeof(saved_gamedir) - 1] = 0;

	fs_num_packdirs = 0;
	fs_modstack_str[0] = 0;

	basegame = Cvar_VariableString("gamedir");
	Q_strncpy(list, packs->string, sizeof(list) - 1);
	list[sizeof(list) - 1] = 0;

	p = list;
	while (p && *p)
	{
		char *end;
		semi = strchr(p, ';');
		if (semi)
			*semi++ = 0;
		while (*p == ' ' || *p == '\t')
			p++;
		end = p + strlen(p);
		while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
			*--end = 0;

		if (!*p)
		{
			p = semi;
			continue;
		}
		if (!FS_ModDirSafe(p))
		{
			Com_Printf("WARNING: ignoring unsafe kp_packdirs entry \"%s\"\n", LOG_SERVER | LOG_WARNING, p);
			p = semi;
			continue;
		}
		if (basegame[0] && !Q_stricmp(p, basegame))
		{
			p = semi;
			continue;
		}
		dup = 0;
		for (i = 0; i < fs_num_packdirs; i++)
		{
			if (!Q_stricmp(fs_packdirs[i], p))
			{
				dup = 1;
				break;
			}
		}
		if (!dup && fs_num_packdirs < MAX_FS_PACKDIRS)
		{
			size_t cur = strlen(fs_modstack_str);
			size_t add = strlen(p);
			if (cur + (cur ? 1 : 0) + add < sizeof(fs_modstack_str))
			{
				if (cur)
					strcat(fs_modstack_str, ";");
				strcat(fs_modstack_str, p);
			}
			Q_strncpy(fs_packdirs[fs_num_packdirs], p, sizeof(fs_packdirs[0]) - 1);
			fs_packdirs[fs_num_packdirs][sizeof(fs_packdirs[0]) - 1] = 0;
			fs_num_packdirs++;

			FS_AddGameDirectory(va("%s/%s", fs_basedir->string, p));
		}
		p = semi;
	}

	Q_strncpy(fs_gamedir, saved_gamedir, sizeof(fs_gamedir) - 1);
	fs_gamedir[sizeof(fs_gamedir) - 1] = 0;

	Q_strncpy(fs_mounted_packdirs, packs->string, sizeof(fs_mounted_packdirs) - 1);
	fs_mounted_packdirs[sizeof(fs_mounted_packdirs) - 1] = 0;

	{
		char info_stack[64];
		int idx, out = 0;

		for (idx = 0; fs_modstack_str[idx] && out < (int)sizeof(info_stack) - 1; idx++)
			info_stack[out++] = (fs_modstack_str[idx] == ';') ? ',' : fs_modstack_str[idx];
		info_stack[out] = 0;
		Cvar_FullSet("modstack", info_stack, CVAR_SERVERINFO | CVAR_NOSET);
	}
	FS_FlushCache();
}

int FS_GetPackDirCount (void)
{
	return fs_num_packdirs;
}

const char *FS_GetPackDir (int index)
{
	if (index < 0 || index >= fs_num_packdirs)
		return NULL;
	return fs_packdirs[index];
}

const char *FS_GetModStackString (void)
{
	return fs_modstack_str;
}

qboolean FS_IsMountedPackDir (const char *dir)
{
	int i;

	if (!dir || !dir[0])
		return false;
	for (i = 0; i < fs_num_packdirs; i++)
	{
		if (!Q_stricmp(fs_packdirs[i], dir))
			return true;
	}
	return false;
}

static qboolean FS_PathMatchesPrefix (const char *candidate, const char *prefix, size_t prefixlen)
{
	if (!candidate || strncmp(candidate, prefix, prefixlen) != 0)
		return false;
	return candidate[prefixlen] == 0 || candidate[prefixlen] == '/';
}

int FS_OpenFileInModDir (const char *moddir, const char *relpath, FILE **file, int openHandle, qboolean *closeHandle)
{
	char			prefix[MAX_OSPATH];
	char			netpath[MAX_OSPATH];
	char			lowered[MAX_QPATH];
	size_t			prefixlen, rlen;
	searchpath_t	*search;
	struct stat		statInfo;

	if (file)
		*file = NULL;
	if (closeHandle)
		*closeHandle = false;
	lastpakfile = NULL;

	if (!moddir || !relpath || !relpath[0] || !FS_IsMountedPackDir(moddir))
		return -1;
	if (strstr(relpath, "..") || strchr(relpath, '\\') || strchr(relpath, ':') || relpath[0] == '/')
		return -1;

	Com_sprintf(prefix, sizeof(prefix), "%s/%s", fs_basedir->string, moddir);
	prefixlen = strlen(prefix);
	rlen = strlen(relpath);

	/* Direct pakN.pak file on disk in the moddir (for downloading PAKs directly). */
	if (rlen == 8 && !Q_strncasecmp(relpath, "pak", 3) &&
		relpath[3] >= '0' && relpath[3] <= '9' && !Q_stricmp(relpath + 4, ".pak"))
	{
		int filelen;
		Com_sprintf(netpath, sizeof(netpath), "%s/%s", prefix, relpath);
		if (openHandle == HANDLE_NONE)
			return Sys_FileLength(netpath);
		if (stat(netpath, &statInfo) || (statInfo.st_mode & S_IFDIR))
			return -1;
		*file = fopen(netpath, "rb");
		if (!*file)
			return -1;
		if (closeHandle)
			*closeHandle = true;
		filelen = FS_filelength(*file);
		return filelen;
	}

	Q_strncpy(lowered, relpath, sizeof(lowered) - 1);
	lowered[sizeof(lowered) - 1] = 0;
	fast_strlwr(lowered);

	for (search = fs_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			pack_t		*pak = search->pack;
			packfile_t	*entry;

			if (!FS_PathMatchesPrefix(pak->filename, prefix, prefixlen))
				continue;
			if (pak->type != PAK_QUAKE)
				continue;
			entry = rbfind(lowered, pak->rb);
			if (entry)
			{
				entry = *(packfile_t **)entry;
				if (openHandle != HANDLE_NONE && file)
				{
					if (openHandle == HANDLE_DUPE)
					{
						*file = fopen(pak->filename, "rb");
						if (closeHandle)
							*closeHandle = true;
					}
					else
					{
						*file = pak->h.handle;
						if (closeHandle)
							*closeHandle = false;
					}
					if (!*file)
						return -1;
					if (fseek(*file, entry->filepos, SEEK_SET))
						Com_Error(ERR_FATAL, "Couldn't seek to offset %u for %s in %s", entry->filepos, entry->name, pak->filename);
				}
				lastpakfile = pak->filename;
				return entry->filelen;
			}
		}
		else if (!fs_noextern->intvalue)
		{
			int filelen;

			if (Q_stricmp(search->filename, prefix) != 0)
				continue;
			Com_sprintf(netpath, sizeof(netpath), "%s/%s", search->filename, relpath);
			if (openHandle == HANDLE_NONE)
			{
				filelen = Sys_FileLength(netpath);
				if (filelen != -1)
					return filelen;
				continue;
			}
			if (stat(netpath, &statInfo) || (statInfo.st_mode & S_IFDIR))
				continue;
			if (file)
			{
				*file = fopen(netpath, "rb");
				if (!*file)
					continue;
				if (closeHandle)
					*closeHandle = true;
				return FS_filelength(*file);
			}
		}
	}

	return -1;
}

qboolean FS_FindFileOwnerModDir (const char *relpath, char *out_moddir, int out_size)
{
	char			lowered[MAX_QPATH];
	char			netpath[MAX_OSPATH];
	searchpath_t	*search;
	int				i;

	if (out_moddir && out_size > 0)
		out_moddir[0] = 0;
	if (!relpath || !relpath[0] || fs_num_packdirs <= 0)
		return false;

	Q_strncpy(lowered, relpath, sizeof(lowered) - 1);
	lowered[sizeof(lowered) - 1] = 0;
	fast_strlwr(lowered);

	for (search = fs_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			pack_t *pak = search->pack;
			if (pak->type == PAK_QUAKE && rbfind(lowered, pak->rb))
				return false;
		}
		else if (!fs_noextern->intvalue)
		{
			Com_sprintf(netpath, sizeof(netpath), "%s/%s", search->filename, relpath);
			if (Sys_FileLength(netpath) != -1)
			{
				for (i = 0; i < fs_num_packdirs; i++)
				{
					char modpath[MAX_OSPATH];
					Com_sprintf(modpath, sizeof(modpath), "%s/%s", fs_basedir->string, fs_packdirs[i]);
					if (!Q_stricmp(search->filename, modpath))
					{
						if (out_moddir && out_size > 0)
						{
							Q_strncpy(out_moddir, fs_packdirs[i], (size_t)(out_size - 1));
							out_moddir[out_size - 1] = 0;
						}
						return true;
					}
				}
				return false;
			}
		}
	}
	return false;
}

void FS_ReloadPAKs (void)
{
	const char		*dir;
	searchpath_t	*next;

	//
	// free up any current game dir info
	//
	while (fs_searchpaths != fs_base_searchpaths)
	{
		if (fs_searchpaths->pack)
		{
			fclose (fs_searchpaths->pack->h.handle);
			rbdestroy (fs_searchpaths->pack->rb);
			Z_Free (fs_searchpaths->pack);
		}
		next = fs_searchpaths->next;
		Z_Free (fs_searchpaths);
		fs_searchpaths = next;
	}

	fs_mounted_packdirs[0] = 0;
	fs_num_packdirs = 0;
	fs_modstack_str[0] = 0;

	dir = Cvar_VariableString ("gamedir");

	if (dir[0] && strcmp(dir, BASEDIRNAME))
		FS_AddGameDirectory (va("%s/%s", fs_basedir->string, dir) );

	FS_AddPackDirs ();
}

/*
================
FS_SetGamedir

Sets the gamedir and path to a different directory.
================
*/
void FS_SetGamedir (const char *dir)
{
	searchpath_t	*next;

	if (strstr(dir, "..") || strchr(dir, '/')
		|| strchr(dir, '\\') || strchr(dir, ':') )
	{
		Com_Printf ("Gamedir '%s' should be a single filename, not a path\n", LOG_GENERAL, dir);
		return;
	}

	//
	// free up any current game dir info
	//
	while (fs_searchpaths != fs_base_searchpaths)
	{
		if (fs_searchpaths->pack)
		{
			fclose (fs_searchpaths->pack->h.handle);
			rbdestroy (fs_searchpaths->pack->rb);
			Z_Free (fs_searchpaths->pack);
		}
		next = fs_searchpaths->next;
		Z_Free (fs_searchpaths);
		fs_searchpaths = next;
	}

	fs_mounted_packdirs[0] = 0;
	fs_num_packdirs = 0;
	fs_modstack_str[0] = 0;

	//
	// flush all data, so it will be forced to reload
	//

	FS_FlushCache();

	if (!strcmp(dir,BASEDIRNAME) || (*dir == 0))
	{
		Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s/%s", fs_basedir->string, BASEDIRNAME);
		Cvar_FullSet ("gamedir", "", CVAR_NOSET);
		Cvar_FullSet ("game", "", CVAR_LATCH|CVAR_SERVERINFO);
	}
	else
	{
		Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s/%s", fs_basedir->string, dir);
		Cvar_FullSet ("gamedir", dir, CVAR_NOSET);
		FS_AddGameDirectory (va("%s/%s", fs_basedir->string, dir) );
	}

	// MH: "clientdir" allows clients to use a different game directory (default to same as server)
	Cvar_FullSet ("clientdir", Cvar_VariableString("gamedir"), CVAR_LATCH);
	FS_AddPackDirs ();
}


/*
================
FS_Link_f

Creates a filelink_t
================
*/
static void FS_Link_f (void)
{
	char		*to;
	filelink_t	*l, **prev;

	if (Cmd_Argc() != 3)
	{
		Com_Printf ("Purpose: Create a link from one file system path to another.\n"
					"Syntax : link <from> <to>\n"
					"Example: link maps ./action/maps\n", LOG_GENERAL); // MH: fixed example
		return;
	}

	//r1: validate destination. prevents people from reading outside the q2 dir
	//if rcon pass is compromised for example, rcon link ./baseq2/maps/lol.bsp /etc/passwd, download maps/lol.bsp
	to = Cmd_Argv(2);

	if (to[0])
	{
		if (strstr (to, "..") || strchr (to, '\\') || *to != '.')
		{
			Com_Printf ("Bad destination path.\n", LOG_GENERAL);
			return;
		}
	}

	// see if the link already exists
	prev = &fs_links;
	for (l=fs_links ; l ; l=l->next)
	{
		if (!strcmp (l->from, Cmd_Argv(1)))
		{
			Z_Free (l->to);
			if (!*to)
			{	// delete it
				*prev = l->next;
				Z_Free (l->from);
				Z_Free (l);
				return;
			}
			l->to = CopyString (to, TAGMALLOC_LINK);
			return;
		}
		prev = &l->next;
	}

	// create a new link
	l = Z_TagMalloc(sizeof(*l), TAGMALLOC_LINK);
	l->next = fs_links;
	fs_links = l;
	l->from = CopyString(Cmd_Argv(1), TAGMALLOC_LINK);
	l->fromlength = (int)strlen(l->from);
	l->to = CopyString(Cmd_Argv(2), TAGMALLOC_LINK);
}

/*
** FS_ListFiles
*/
char /*@null@*/ **FS_ListFiles( char *findname, int *numfiles, uint32 musthave, uint32 canthave )
{
	char *s;
	int nfiles = 0;
	char **list = 0;

	s = Sys_FindFirst( findname, musthave, canthave );
	while ( s )
	{
		if ( s[strlen(s)-1] != '.' )
			nfiles++;
		s = Sys_FindNext( musthave, canthave );
	}
	Sys_FindClose ();

	if ( !nfiles )
		return NULL;

	nfiles++; // add space for a guard
	*numfiles = nfiles;

	list = malloc( sizeof( char * ) * nfiles );
	memset( list, 0, sizeof( char * ) * nfiles );

	s = Sys_FindFirst( findname, musthave, canthave );
	nfiles = 0;
	while ( s )
	{
		if ( s[strlen(s)-1] != '.' )
		{
			list[nfiles] = strdup( s );
#ifdef _WIN32
			Q_strlwr( list[nfiles] );
#endif
			nfiles++;
		}
		s = Sys_FindNext( musthave, canthave );
	}
	Sys_FindClose ();

	return list;
}

/*
** FS_Dir_f
*/
static void FS_Dir_f( void )
{
	char	*path = NULL;
	char	findname[1024];
	char	wildcard[1024] = "*.*";
	char	**dirnames;
	int		ndirs;

	if ( Cmd_Argc() != 1 )
	{
		//r1: another overflow was here!
		Q_strncpy( wildcard, Cmd_Argv( 1 ), sizeof(wildcard)-1);
	}

	while ( ( path = FS_NextPath( path ) ) != NULL )
	{
		char *tmp = findname;

		Com_sprintf( findname, sizeof(findname), "%s/%s", path, wildcard );

		while ( *tmp != 0 )
		{
			if ( *tmp == '\\' ) 
				*tmp = '/';
			tmp++;
		}
		Com_Printf( "Directory of %s\n", LOG_GENERAL, findname );
		Com_Printf( "----\n", LOG_GENERAL );

		if ( ( dirnames = FS_ListFiles( findname, &ndirs, 0, 0 ) ) != 0 )
		{
			int i;

			for ( i = 0; i < ndirs-1; i++ )
			{
				if ( strrchr( dirnames[i], '/' ) )
					Com_Printf( "%s\n", LOG_GENERAL, strrchr( dirnames[i], '/' ) + 1 );
				else
					Com_Printf( "%s\n", LOG_GENERAL, dirnames[i] );

				free( dirnames[i] );
			}
			free( dirnames );
		}
		Com_Printf( "\n", LOG_GENERAL );
	};
}

/*
============
FS_Path_f

============
*/
static void FS_Path_f (void)
{
	searchpath_t	*s;
	filelink_t		*l;

	Com_Printf ("Current search path:\n", LOG_GENERAL);
	for (s=fs_searchpaths ; s ; s=s->next)
	{
		if (s == fs_base_searchpaths)
			Com_Printf ("----------\n", LOG_GENERAL);
		if (s->pack)
			Com_Printf ("%s (%i files)\n", LOG_GENERAL, s->pack->filename, s->pack->numfiles);
		else
			Com_Printf ("%s\n", LOG_GENERAL, s->filename);
	}

	Com_Printf ("\nLinks:\n", LOG_GENERAL);
	for (l=fs_links ; l ; l=l->next)
		Com_Printf ("%s : %s\n", LOG_GENERAL, l->from, l->to);
}

/*
================
FS_NextPath

Allows enumerating all of the directories in the search path
================
*/
char /*@null@*/ *FS_NextPath (const char *prevpath)
{
	searchpath_t	*s;
	char			*prev;

	// MH: fs_gamedir is in fs_searchpaths so don't return it separately

	prev = NULL;
	for (s=fs_searchpaths ; s ; s=s->next)
	{
		if (s->pack)
			continue;
		if (prevpath == prev)
			return s->filename;
		prev = s->filename;
	}

	return NULL;
}

#ifdef LINUX
// MH: change uppercase filenames to lowercase on Linux
#include <dirent.h>
#include <errno.h>

static int FixFileNames(const char *path)
{
	DIR *d;
	struct dirent *de;
	int found = 0;

	d = opendir(path);
	if (!d)
		return 0;

	while (de = readdir(d))
	{
		char *p;
		for (p = de->d_name; *p; p++)
		{
			if (*p >= 'A' && *p <= 'Z')
			{
				char newname[MAX_OSPATH];
				char *name = va("%s/%s", path, de->d_name);
				Q_strncpy(newname, name, sizeof(newname) - 1);
				Q_strlwr(newname);
				if (!access(newname, 4))
					Com_Printf ("Didn't fix %s (lowercase file exists)\n", LOG_GENERAL|LOG_ERROR, name);
				else if (rename(name, newname))
					Com_Printf ("Couldn't fix %s (%s)\n", LOG_GENERAL|LOG_ERROR, name, strerror(errno));
				else
				{
					Com_Printf ("Fixed %s\n", LOG_GENERAL, name);
					if (de->d_type == DT_DIR)
						Q_strlwr(de->d_name);
				}
				found++;
				break;
			}
		}
		if (de->d_type == DT_DIR && strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
		{
			char newpath[MAX_OSPATH];
			Q_strncpy(newpath, va("%s/%s", path, de->d_name), sizeof(newpath) - 1);
			found += FixFileNames(newpath);
		}
	}
	closedir(d);

	return found;
}

void FS_FixFileNames_f (void)
{
	if (!FixFileNames("."))
		Com_Printf ("No uppercase files found.\n", LOG_GENERAL);
}
#endif

/*
================
FS_InitFilesystem
================
*/
void FS_InitFilesystem (void)
{
	current_filename = "unknown";

	Cmd_AddCommand ("path", FS_Path_f);
	Cmd_AddCommand ("link", FS_Link_f);
	Cmd_AddCommand ("dir", FS_Dir_f );

	//r1: search for a file
	Cmd_AddCommand ("whereis", FS_WhereIs_f);

	//r1: allow manual cache flushing
	Cmd_AddCommand ("fsflushcache", FS_FlushCache);

	//r1: fs stats
	Cmd_AddCommand ("fs_stats", FS_Stats_f);

	//r1: binary tree filesystem cache
	FS_InitCache ();

	//r1: init fs cache
	//FS_FlushCache ();

#ifdef LINUX
	// MH: change uppercase filenames to lowercase on Linux
	Cmd_AddCommand ("fixfilenames", FS_FixFileNames_f);
#endif

	//
	// basedir <path>
	// allows the game to run from outside the data tree
	//
	fs_basedir = Cvar_Get ("basedir", ".", CVAR_NOSET);
#ifdef DEDICATED_ONLY
	fs_cache = Cvar_Get ("fs_cache", "0", 0); // MH: disabled by default
#else
	fs_cache = Cvar_Get ("fs_cache", "7", 0);
#endif
	fs_noextern = Cvar_Get ("fs_noextern", "0", 0);

	//
	// start up with baseq2 by default
	//
	FS_AddGameDirectory (va("%s/"BASEDIRNAME, fs_basedir->string) );

	// any set gamedirs will be freed up to here
	fs_base_searchpaths = fs_searchpaths;

	// check for game override
	fs_gamedirvar = Cvar_Get ("game", "", CVAR_LATCH|CVAR_SERVERINFO);
	if (fs_gamedirvar->string[0])
		FS_SetGamedir (fs_gamedirvar->string);
	else
		FS_AddPackDirs ();
}

/*
===========
FS_ListMapsAll

Returns a malloc'd array of bare map filenames ("kpdm1.bsp") discovered across
every search directory and pack archive (ending with a NULL guard element,
matching FS_ListFiles conventions so caller frees [0 .. *out_num - 2] and list).
===========
*/
char **FS_ListMapsAll (int *out_num)
{
	searchpath_t	*s;
	char			**list = NULL;
	int				cap = 0, count = 0;

	if (out_num)
		*out_num = 0;

	for (s = fs_searchpaths; s; s = s->next)
	{
		if (s->pack)
		{
			if (s->pack->rb)
			{
				const void *val;
				for (val = rblookup (RB_LUFIRST, NULL, s->pack->rb);
					val != NULL;
					val = rblookup (RB_LUNEXT, val, s->pack->rb))
				{
					const char *name = (const char *)val;
					size_t len;
					if (Q_strncasecmp (name, "maps/", 5) != 0)
						continue;
					name += 5;
					if (strchr (name, '/') || strchr (name, '\\'))
						continue;
					len = strlen (name);
					if (len <= 4 || Q_stricmp (name + len - 4, ".bsp") != 0)
						continue;
					if (count + 2 > cap)
					{
						int ncap = cap ? cap * 2 : 256;
						char **nlist = (char **)realloc (list, sizeof(char *) * (size_t)ncap);
						if (!nlist)
							break;
						list = nlist;
						cap = ncap;
					}
					list[count++] = strdup (name);
				}
			}
		}
		else if (s->filename[0])
		{
			char findname[1024];
			char **dirnames;
			int ndirs = 0, i;

			Com_sprintf (findname, sizeof(findname), "%s/maps/*.bsp", s->filename);
			dirnames = FS_ListFiles (findname, &ndirs, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM);
			if (dirnames)
			{
				for (i = 0; i < ndirs - 1; i++)
				{
					const char *base = dirnames[i];
					const char *sl = strrchr (base, '/');
					const char *bs = strrchr (base, '\\');
					if (bs && (!sl || bs > sl))
						sl = bs;
					if (sl)
						base = sl + 1;
					if (base[0])
					{
						if (count + 2 > cap)
						{
							int ncap = cap ? cap * 2 : 256;
							char **nlist = (char **)realloc (list, sizeof(char *) * (size_t)ncap);
							if (!nlist)
								break;
							list = nlist;
							cap = ncap;
						}
						list[count++] = strdup (base);
					}
					free (dirnames[i]);
				}
				free (dirnames);
			}
		}
	}

	if (!list || count == 0)
	{
		free (list);
		return NULL;
	}

	list[count] = NULL;
	if (out_num)
		*out_num = count + 1;
	return list;
}

#define KP_STOCK_MAP_MTIME	930700800u	/* 1999-06-30 00:00:00 UTC (Kingpin retail release) */

static qboolean FS_PathIsStockPak0 (const char *pakpath)
{
	const char *base, *p;
	size_t len;

	if (!pakpath || !pakpath[0])
		return false;
	base = pakpath;
	for (p = pakpath; *p; p++)
	{
		if (*p == '/' || *p == '\\')
			base = p + 1;
	}
	len = strlen (base);
	return (len == 8 && Q_stricmp (base, "pak0.pak") == 0) ? true : false;
}

static unsigned int FS_GetHandleMtime (FILE *f, const char *pakname)
{
	if (pakname && FS_PathIsStockPak0 (pakname))
		return KP_STOCK_MAP_MTIME;
	if (!f)
		return 0u;
#ifdef _WIN32
	{
		struct __stat64 st;
		int fd = _fileno (f);
		if (fd >= 0 && _fstat64 (fd, &st) == 0 && st.st_mtime >= 852076800 && st.st_mtime <= 4294967000LL)
			return (unsigned int)st.st_mtime;
	}
#else
	{
		struct stat st;
		int fd = fileno (f);
		if (fd >= 0 && fstat (fd, &st) == 0 && st.st_mtime >= 852076800 && (unsigned long long)st.st_mtime <= 4294967000ULL)
			return (unsigned int)st.st_mtime;
	}
#endif
	return 0u;
}

/*
===========
FS_ReadBspMetaEx

Reads only the 16-byte BSP header + LUMP_ENTITIES (works for loose .bsp and .pak entries,
and both IBSP and QBSP v38) to extract worldspawn "message", gamemode spawn flags, and
file modification timestamp.
===========
*/
qboolean FS_ReadBspMetaEx (const char *bspname, char *out_title, int title_size, int *out_flags, unsigned int *out_mtime)
{
	char		path[MAX_QPATH];
	FILE		*f = NULL;
	qboolean	closeHandle = true;
	int			filelen;
	long		base_ofs;
	int			hdr[4];
	int			read_len;
	char		*buf;

	if (out_title && title_size > 0)
		out_title[0] = 0;
	if (out_flags)
		*out_flags = 0;
	if (out_mtime)
		*out_mtime = 0u;
	if (!bspname || !bspname[0])
		return false;

	Com_sprintf (path, sizeof(path), "maps/%s.bsp", bspname);
	filelen = FS_FOpenFile (path, &f, HANDLE_OPEN, &closeHandle);
	if (filelen < 16 || !f)
	{
		if (f && closeHandle)
			FS_FCloseFile (f);
		return false;
	}

	base_ofs = ftell (f);
	if (base_ofs < 0 || fread (hdr, sizeof(int), 4, f) != 4)
	{
		if (closeHandle)
			FS_FCloseFile (f);
		return false;
	}

	if ((hdr[0] != IDBSPHEADER && hdr[0] != IDQBSPHEADER) || hdr[1] != BSPVERSION)
	{
		if (closeHandle)
			FS_FCloseFile (f);
		return false;
	}

	if (out_mtime)
		*out_mtime = FS_GetHandleMtime (f, lastpakfile);

	if (hdr[2] < 16 || hdr[3] <= 0 || hdr[2] + hdr[3] > filelen)
	{
		if (closeHandle)
			FS_FCloseFile (f);
		return true;
	}

	read_len = hdr[3];
	if (read_len > 524288)
		read_len = 524288;

	buf = (char *)malloc ((size_t)read_len + 1);
	if (!buf)
	{
		if (closeHandle)
			FS_FCloseFile (f);
		return true;
	}

	if (fseek (f, base_ofs + hdr[2], SEEK_SET) == 0
		&& (int)fread (buf, 1, (size_t)read_len, f) == read_len)
	{
		buf[read_len] = 0;
		KP_Vote_ParseEntLump (buf, read_len, out_title, title_size, out_flags);
	}

	free (buf);
	if (closeHandle)
		FS_FCloseFile (f);
	return true;
}

qboolean FS_ReadBspMeta (const char *bspname, char *out_title, int title_size, int *out_flags)
{
	return FS_ReadBspMetaEx (bspname, out_title, title_size, out_flags, NULL);
}

static qboolean FS_StatLocalPath (const char *ospath, unsigned int *out_size, unsigned int *out_mtime)
{
#ifdef _WIN32
	struct __stat64 st;
	if (_stat64 (ospath, &st) != 0 || st.st_size < 16)
		return false;
	if (out_size)
		*out_size = (st.st_size > 0xFFFFFFFFLL) ? 0xFFFFFFFFu : (unsigned int)st.st_size;
	if (out_mtime)
		*out_mtime = (st.st_mtime >= 852076800 && st.st_mtime <= 4294967000LL) ? (unsigned int)st.st_mtime : 0u;
	return true;
#else
	struct stat st;
	if (stat (ospath, &st) != 0 || st.st_size < 16)
		return false;
	if (out_size)
		*out_size = ((unsigned long long)st.st_size > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (unsigned int)st.st_size;
	if (out_mtime)
		*out_mtime = (st.st_mtime >= 852076800 && (unsigned long long)st.st_mtime <= 4294967000ULL) ? (unsigned int)st.st_mtime : 0u;
	return true;
#endif
}

/*
===========
FS_StatBsp

Lightweight size + mtime lookup for maps/<bspname>.bsp matching FS_FOpenFile search order
(including loose maps/<name>.bsp override over .pak entries in the same gamedir_rank)
without opening or reading loose BSP files.
===========
*/
qboolean FS_StatBsp (const char *bspname, unsigned int *out_size, unsigned int *out_mtime)
{
	char			path[MAX_QPATH];
	char			lowered[MAX_QPATH];
	char			netpath[MAX_OSPATH];
	filelink_t		*link;
	searchpath_t	*search;

	if (out_size)
		*out_size = 0u;
	if (out_mtime)
		*out_mtime = 0u;
	if (!bspname || !bspname[0])
		return false;

	Com_sprintf (path, sizeof(path), "maps/%s.bsp", bspname);
	Q_strncpy (lowered, path, sizeof(lowered) - 1);
	lowered[sizeof(lowered) - 1] = 0;
	fast_strlwr (lowered);

	if (!fs_noextern || !fs_noextern->intvalue)
	{
		for (link = fs_links; link; link = link->next)
		{
			if (!strncmp (path, link->from, link->fromlength))
			{
				Com_sprintf (netpath, sizeof(netpath), "%s%s", link->to, path + link->fromlength);
				return FS_StatLocalPath (netpath, out_size, out_mtime);
			}
		}
	}

	for (search = fs_searchpaths; search; search = search->next)
	{
		if (search->pack && (!fs_noextern || !fs_noextern->intvalue))
		{
			searchpath_t *s2;
			for (s2 = search->next; s2 && s2->gamedir_rank == search->gamedir_rank; s2 = s2->next)
			{
				if (s2->pack)
					continue;
				Com_sprintf (netpath, sizeof(netpath), "%s/%s", s2->filename, path);
				if (FS_StatLocalPath (netpath, out_size, out_mtime))
					return true;
			}
		}
		if (search->pack)
		{
			pack_t *pak = search->pack;
			if (pak->type == PAK_QUAKE && pak->rb)
			{
				void *found = rbfind (lowered, pak->rb);
				if (found)
				{
					packfile_t *entry = *(packfile_t **)found;
					if (entry && entry->filelen >= 16)
					{
						if (out_size)
							*out_size = (unsigned int)entry->filelen;
						if (out_mtime)
							*out_mtime = FS_GetHandleMtime (pak->h.handle, pak->filename);
						return true;
					}
					return false;
				}
			}
		}
		else if (!fs_noextern || !fs_noextern->intvalue)
		{
			Com_sprintf (netpath, sizeof(netpath), "%s/%s", search->filename, path);
			if (FS_StatLocalPath (netpath, out_size, out_mtime))
				return true;
		}
	}

	return false;
}
