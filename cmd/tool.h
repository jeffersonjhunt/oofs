/* tool.h: the oofs command's pieces (F7), shared with its tests and the fuzzer: paths on a volume (vol.c), the
 * OO-Single walk, pack and unpack (osg.c), and the bundle check (bundle.c). Host code over liboofs's interface:
 * these may allocate, and run on Linux only. */
#ifndef OOFS_TOOL_H
#define OOFS_TOOL_H

#include <stddef.h>
#include <stdint.h>
#include "oofs.h"

#define TOOL_DEPTH  64              /* folders nested in an OO-Single file at most, and in a copy */
#define TOOL_CHUNK  65536u          /* the bytes a copy moves at a time */

/* ---- vol.c: paths and changes ---- */

/* The entry at path (UTF-8, from the root; empty components skipped, "." and ".." as Linux reads them; a leading
 * ':' ignored): 0, OOFS_ENOENT, OOFS_ENOTDIR, or OOFS_ENAME for a component no volume name can be. */
int tool_resolve(struct oofs *v, const char *path, struct oofs_entry *e);
/* path's folder (in parent) and its last component as a volume name (Latin-1, in name, OOFS_NAME_MAX bytes, *len):
 * 0, OOFS_EINVAL for the root, ".", ".." or a name past its folder, or tool_resolve's errors for the folder. */
int tool_split(struct oofs *v, const char *path, struct oofs_entry *parent, uint8_t *name, uint16_t *len);
/* A name of a host file (UTF-8, no '/') as a volume name: its length, or OOFS_ENAME. */
int tool_name_in(const char *s, uint8_t *name);
/* A volume name as UTF-8, NUL-terminated (out holds 2 * len + 1). */
void tool_name_out(const uint8_t *name, uint16_t len, char *out);
/* The display name of entry e: its name, or the volume's for the root (UTF-8 in out, 2 * 255 + 1 bytes). */
void tool_entry_name(const struct oofs *v, const struct oofs_entry *e, char *out);
/* Make a file or folder, and (typed) give a file the type its extension gives, as one change (oofs_begin). */
int tool_create(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len, uint16_t kind, int typed,
                struct oofs_entry *e);
/* Remove name in parent and, if it is a folder, everything inside it. */
int tool_rmtree(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len);
/* 1 if id is folder anc or inside it. */
int tool_inside(struct oofs *v, uint32_t id, uint32_t anc);

/* ---- osg.c: OO-Single (spec/single.md) ---- */

struct osg_out {                    /* where a pack goes, in order */
    int (*put)(void *user, const void *buf, uint32_t n);    /* 0, or an oofs_err */
    void *user;
};
struct osg_in {                     /* an OO-Single file to read, anywhere */
    int (*get)(void *user, uint64_t off, void *buf, uint32_t n);
    void *user;
    uint64_t size;
};

/* Pack entry e (a file, or a folder and all inside it) into out. 0, or an error with a line of text in why. */
int osg_pack(struct oofs *v, const struct oofs_entry *e, const struct osg_out *out, char *why, size_t whylen);
/* Check an OO-Single file whole, writing nothing: every footer, length, CRC, name and attribute stream in it. */
int osg_verify(const struct osg_in *in, char *why, size_t whylen);
/* Unpack in into folder parent, as name (len bytes, Latin-1; 0 to take the file's own): osg_verify first, so a
 * damaged or hostile file writes nothing; then the entries, their data, items and metadata. A failure after that
 * (a full volume, a name already there) removes what it made. *id the new entry's. */
int osg_unpack(struct oofs *v, const struct osg_in *in, uint32_t parent, const uint8_t *name, uint16_t len,
               uint32_t *id, char *why, size_t whylen);
/* The top entry's name in in (UTF-8, out holds OOFS_OSG_NAME_MAX + 1): 0, or an error with why. */
int osg_name(const struct osg_in *in, char *out, char *why, size_t whylen);

/* ---- bundle.c: the bundle check (spec/single.md, "The bundle check") ---- */

enum { BC_NOTE = 0, BC_PROBLEM = 1 };
typedef void (*bundle_report_fn)(void *user, int level, uint32_t line, const char *msg);
/* Check the bundle at folder e: each problem and note through report (line: INFO's line, 0 for none). The
 * problems found, or a negative oofs_err when the volume couldn't be read. Changes nothing. */
int bundle_check(struct oofs *v, const struct oofs_entry *e, bundle_report_fn report, void *user);
/* The creator INFO names, for bundle -m: 0 and the code, or OOFS_ENOENT (no INFO, or no CREATOR), OOFS_ECORRUPT
 * (a bad line or code). */
int bundle_info_creator(struct oofs *v, const struct oofs_entry *e, uint8_t *creator);
/* A code against the registry: "breaks the registry's rules" or "not registered" or 0 (fine, or private).
 * kind 't' a type, 'c' a creator, 'k' a class. */
const char *bundle_code_problem(const uint8_t *code, int kind);

#endif
