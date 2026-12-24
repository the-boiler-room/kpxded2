/*
 * server/sv_httpdl.h -- Step 5a HTTP/HTTPS FastDL configuration, strict URL &
 *                       anti-SSRF validator, \x7Fp httpdl framing, and UDP fallback.
 */
#ifndef _SV_HTTPDL_H
#define _SV_HTTPDL_H

typedef enum
{
	HTTPDL_OK = 0,
	HTTPDL_ERR_EMPTY,
	HTTPDL_ERR_TOO_LONG,
	HTTPDL_ERR_BAD_CHAR,
	HTTPDL_ERR_BAD_SCHEME,
	HTTPDL_ERR_USERINFO,
	HTTPDL_ERR_QUERY_OR_FRAG,
	HTTPDL_ERR_BAD_HOST,
	HTTPDL_ERR_PRIVATE_HOST,
	HTTPDL_ERR_BAD_PORT,
	HTTPDL_ERR_BAD_PATH,
	HTTPDL_ERR_BAD_HASH
} sv_httpdl_status_t;

extern cvar_t *sv_downloadurl;
extern cvar_t *sv_downloadurl_allow_private;

void SV_HttpDL_Init (void);

/* Validate and normalize base URL (adds trailing '/' if missing).
 * Enforces http:// or https:// only, rejects credentials/query/fragment/control chars,
 * and rejects loopback/RFC1918/link-local/metadata hosts when allow_private == false. */
sv_httpdl_status_t SV_HttpDL_ValidateBaseUrl (const char *url, qboolean allow_private,
	char *normalized_out, size_t normalized_size);

/* Validate relative game download path (anti-traversal, Windows device names, no executables). */
sv_httpdl_status_t SV_HttpDL_ValidateRelPath (const char *rel_path);

/* Validate optional 64-char hex SHA-256 string (NULL or "" is accepted as omitted). */
sv_httpdl_status_t SV_HttpDL_ValidateSha256 (const char *sha256_hex);

/* Build full normalized file URL (<base><rel_path>) with full validation. */
sv_httpdl_status_t SV_HttpDL_BuildFileUrl (const char *base_url, const char *rel_path,
	qboolean allow_private, char *out_url, size_t out_size);

/* Format KPX \x7Fp httpdl base announcement or per-file directive.
 * Returns true on valid directive; false signals automatic fallback to UDP download. */
qboolean SV_HttpDL_FormatBaseDirective (const char *base_url, qboolean allow_private,
	char *out_cmd, size_t out_size);

qboolean SV_HttpDL_FormatFileDirective (const char *base_url, const char *rel_path,
	const char *sha256_hex, uint64 file_size, qboolean allow_private,
	char *out_cmd, size_t out_size);

const char *SV_HttpDL_StatusString (sv_httpdl_status_t st);

#endif /* _SV_HTTPDL_H */
