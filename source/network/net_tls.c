/*
	Copyright (c) 2026 lberwa

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

/* mbedtls 3.6 (PC: the system's libmbedtls-dev) and 4.0 (Wii: the build in
 * portlibs that Python/curl link too) differ in how they get random numbers
 * and parse keys; that is all in the MBEDTLS_VERSION_MAJOR branches here. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <mbedtls/build_info.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>
#if MBEDTLS_VERSION_MAJOR < 4
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#endif

#include "../platform/thread.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_tls.h"

#define EXTRA_ROOTS_FILE "tls_roots.pem"
#define TLS_RECORD_HANDSHAKE 0x16 /* first byte of every TLS hello */

extern const char net_tls_builtin_roots[];

/* a server certificate in use; sessions keep the one they started with, so
 * a reload must not free it under them */
struct server_conf {
	mbedtls_ssl_config conf;
	mbedtls_x509_crt chain;
	mbedtls_pk_context key;
	int refs; /* the server (while current) + every session using it */
};

struct net_tls_server {
	char cert_file[512];
	char key_file[512];
	time_t cert_mtime, key_mtime;
	struct server_conf* current;
};

struct net_tls {
	mbedtls_ssl_context ssl;
	int fd;
	bool server;
	bool ready;
	bool failed;
	bool plaintext;
	bool first_read; /* server: the first byte tells TLS from plain text */
	/* length of a write that would block: mbedtls must be called again
	 * with exactly that length (the caller's buffer may have grown) */
	size_t blocked_len;
	struct server_conf* sconf;
	char error[96];
};

static struct thread_mutex lock;
static bool initialized, init_ok;
static char last_error[128];
static mbedtls_x509_crt roots;
static mbedtls_ssl_config client_conf;
static bool (*clock_override)(int64_t*);
/* the time of the last date check came from the internet (or a test) */
static bool time_trusted;
#if MBEDTLS_VERSION_MAJOR < 4
static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
#endif

/* ------------------------------------------------------------- helpers */

void net_tls_lock(void) {
	if(initialized)
		thread_mutex_lock(&lock);
}

void net_tls_unlock(void) {
	if(initialized)
		thread_mutex_unlock(&lock);
}

const char* net_tls_last_error(void) {
	return last_error;
}

void net_tls_set_clock(bool (*now)(int64_t*)) {
	clock_override = now;
}

/* whole file, NUL-terminated (mbedtls wants PEM with its terminator) */
static unsigned char* read_file(const char* path, size_t* len) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	unsigned char* buf = size >= 0 ? malloc((size_t)size + 1) : NULL;
	if(buf && fread(buf, 1, (size_t)size, f) == (size_t)size) {
		buf[size] = 0;
		*len = (size_t)size + 1;
	} else {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	return buf;
}

static time_t file_mtime(const char* path) {
	struct stat st;
	return stat(path, &st) == 0 ? st.st_mtime : 0;
}

/* days since 1970-01-01 of a civil date (proleptic Gregorian) */
static int64_t days_from_civil(int64_t y, int m, int d) {
	y -= m <= 2;
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	int64_t yoe = y - era * 400;
	int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

static int64_t x509_unix(const mbedtls_x509_time* t) {
	return days_from_civil(t->year, t->mon, t->day) * 86400 + t->hour * 3600
		+ t->min * 60 + t->sec;
}

/* now in seconds since 1970: a test clock, the internet time, or the
 * device clock (which may well be wrong on a Wii) */
static int64_t now_unix(void) {
	int64_t t;
	if(clock_override && clock_override(&t)) {
		time_trusted = true;
		return t;
	}
	if(net_time_now(&t)) {
		time_trusted = true;
		return t;
	}
	time_trusted = false;
	return (int64_t)time(NULL);
}

/* mbedtls checks the dates against the device clock; ours are checked
 * against now_unix() instead */
static int verify_dates(void* ctx, mbedtls_x509_crt* crt, int depth,
						uint32_t* flags) {
	(void)ctx;
	(void)depth;
	*flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED
						  | MBEDTLS_X509_BADCERT_FUTURE);
	int64_t now = now_unix();
	if(now < x509_unix(&crt->valid_from))
		*flags |= MBEDTLS_X509_BADCERT_FUTURE;
	if(now > x509_unix(&crt->valid_to))
		*flags |= MBEDTLS_X509_BADCERT_EXPIRED;
	return 0;
}

/* ----------------------------------------------------------- the socket */

static int bio_send(void* ctx, const unsigned char* buf, size_t len) {
	struct net_tls* t = ctx;
	if(t->fd == NSOCK_INVALID)
		return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
	int n = nsock_send(t->fd, buf, len);
	if(n > 0)
		return n;
	return n == NSOCK_WOULD_BLOCK ? MBEDTLS_ERR_SSL_WANT_WRITE
								  : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int bio_recv(void* ctx, unsigned char* buf, size_t len) {
	struct net_tls* t = ctx;
	if(t->fd == NSOCK_INVALID)
		return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
	int n = nsock_recv(t->fd, buf, len);
	if(n > 0 && t->first_read) {
		t->first_read = false;
		if(buf[0] != TLS_RECORD_HANDSHAKE) {
			t->plaintext = true;
			return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
		}
	}
	if(n > 0)
		return n;
	return n == NSOCK_WOULD_BLOCK ? MBEDTLS_ERR_SSL_WANT_READ : 0; /* 0: EOF */
}

/* ----------------------------------------------------------------- init */

static int set_rng(mbedtls_ssl_config* conf) {
#if MBEDTLS_VERSION_MAJOR < 4
	mbedtls_ssl_conf_rng(conf, mbedtls_ctr_drbg_random, &drbg);
#else
	(void)conf; /* 4.0: the PSA random generator, nothing to set */
#endif
	return 0;
}

static bool load_roots(void) {
	const char* test_ca = getenv("CAVEX_LOBBY_CA");
	if(test_ca && test_ca[0]) {
		size_t len;
		unsigned char* pem = read_file(test_ca, &len);
		int r = pem ? mbedtls_x509_crt_parse(&roots, pem, len) : -1;
		free(pem);
		if(r != 0)
			snprintf(last_error, sizeof(last_error),
					 "CAVEX_LOBBY_CA: cannot read %s", test_ca);
		return r == 0;
	}
	if(mbedtls_x509_crt_parse(&roots,
							  (const unsigned char*)net_tls_builtin_roots,
							  strlen(net_tls_builtin_roots) + 1)
	   != 0) {
		snprintf(last_error, sizeof(last_error), "built-in roots unusable");
		return false;
	}
	/* newer roots without a game update */
	size_t len;
	unsigned char* extra = read_file(EXTRA_ROOTS_FILE, &len);
	if(extra) {
		if(mbedtls_x509_crt_parse(&roots, extra, len) < 0)
			printf("[tls] %s: not every certificate could be read\n",
				   EXTRA_ROOTS_FILE);
		free(extra);
	}
	return true;
}

bool net_tls_init(void) {
	if(initialized)
		return init_ok;
	thread_mutex_init(&lock);
	initialized = true;

	net_tls_lock();
	init_ok = false;
	if(psa_crypto_init() != PSA_SUCCESS) {
		snprintf(last_error, sizeof(last_error), "no random source for TLS");
		net_tls_unlock();
		return false;
	}
#if MBEDTLS_VERSION_MAJOR < 4
	mbedtls_entropy_init(&entropy);
	mbedtls_ctr_drbg_init(&drbg);
	if(mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
							 (const unsigned char*)"cavex", 5)
	   != 0) {
		snprintf(last_error, sizeof(last_error), "no random source for TLS");
		net_tls_unlock();
		return false;
	}
#endif
	mbedtls_x509_crt_init(&roots);
	mbedtls_ssl_config_init(&client_conf);
	if(load_roots()
	   && mbedtls_ssl_config_defaults(&client_conf, MBEDTLS_SSL_IS_CLIENT,
									  MBEDTLS_SSL_TRANSPORT_STREAM,
									  MBEDTLS_SSL_PRESET_DEFAULT)
		   == 0) {
		mbedtls_ssl_conf_authmode(&client_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
		mbedtls_ssl_conf_ca_chain(&client_conf, &roots, NULL);
		mbedtls_ssl_conf_verify(&client_conf, verify_dates, NULL);
		set_rng(&client_conf);
		init_ok = true;
	}
	net_tls_unlock();
	return init_ok;
}

/* ------------------------------------------------------------- sessions */

static struct net_tls* new_session(int fd, mbedtls_ssl_config* conf) {
	struct net_tls* t = calloc(1, sizeof(*t));
	if(!t)
		return NULL;
	t->fd = fd;
	mbedtls_ssl_init(&t->ssl);
	if(mbedtls_ssl_setup(&t->ssl, conf) != 0) {
		mbedtls_ssl_free(&t->ssl);
		free(t);
		return NULL;
	}
	mbedtls_ssl_set_bio(&t->ssl, t, bio_send, bio_recv, NULL);
	return t;
}

struct net_tls* net_tls_client(int fd, const char* hostname) {
	if(!init_ok) {
		if(!last_error[0])
			snprintf(last_error, sizeof(last_error), "TLS is not set up");
		return NULL;
	}
	const char* name_override = getenv("CAVEX_LOBBY_NAME");
	if(name_override && name_override[0])
		hostname = name_override;
	net_tls_lock();
	struct net_tls* t = new_session(fd, &client_conf);
	if(t && mbedtls_ssl_set_hostname(&t->ssl, hostname) != 0) {
		mbedtls_ssl_free(&t->ssl);
		free(t);
		t = NULL;
	}
	net_tls_unlock();
	if(!t)
		snprintf(last_error, sizeof(last_error), "out of memory for TLS");
	return t;
}

struct net_tls* net_tls_accept(struct net_tls_server* s, int fd) {
	if(!s || !s->current)
		return NULL;
	net_tls_lock();
	struct net_tls* t = new_session(fd, &s->current->conf);
	if(t) {
		t->server = true;
		t->first_read = true;
		t->sconf = s->current;
		t->sconf->refs++;
	}
	net_tls_unlock();
	return t;
}

/* a failed handshake or connection: a message for the user */
static int fail(struct net_tls* t, int code) {
	t->failed = true;
	if(t->plaintext) {
		snprintf(t->error, sizeof(t->error), "Plain text (an old game)");
	} else if(code == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
		uint32_t flags = mbedtls_ssl_get_verify_result(&t->ssl);
		if(flags & MBEDTLS_X509_BADCERT_CN_MISMATCH)
			snprintf(t->error, sizeof(t->error),
					 "Secure connection failed: wrong server");
		else if(flags
				& (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE))
			snprintf(t->error, sizeof(t->error), "%s",
					 time_trusted
						 ? "Secure connection failed: certificate expired"
						 : "Could not check the time - TLS failed");
		else if(flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED)
			snprintf(t->error, sizeof(t->error),
					 "Secure connection failed: certificate not trusted");
		else
			snprintf(t->error, sizeof(t->error),
					 "Secure connection failed: certificate not valid");
	} else if(!t->error[0]) {
		snprintf(t->error, sizeof(t->error),
				 "Secure connection failed (-0x%04x)", (unsigned)-code);
	}
	return NSOCK_CLOSED;
}

static bool would_block(int r) {
	return r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
		|| r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
#endif
		;
}

/* the handshake, as far as the socket allows: NSOCK_WOULD_BLOCK (also when
 * done) or NSOCK_CLOSED */
static int handshake_step(struct net_tls* t) {
	if(t->ready)
		return NSOCK_WOULD_BLOCK;
	int r = mbedtls_ssl_handshake(&t->ssl);
	if(r == 0) {
		t->ready = true;
		return NSOCK_WOULD_BLOCK;
	}
	return would_block(r) ? NSOCK_WOULD_BLOCK : fail(t, r);
}

int net_tls_recv(struct net_tls* t, void* data, size_t len) {
	if(!t || t->failed)
		return NSOCK_CLOSED;
	net_tls_lock();
	int res = handshake_step(t);
	if(res == NSOCK_WOULD_BLOCK && t->ready && len > 0) {
		int r = mbedtls_ssl_read(&t->ssl, data, len);
		if(r > 0)
			res = r;
		else if(r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
			res = NSOCK_CLOSED;
		else
			res = would_block(r) ? NSOCK_WOULD_BLOCK : fail(t, r);
	}
	net_tls_unlock();
	return res;
}

int net_tls_send(struct net_tls* t, const void* data, size_t len) {
	if(!t || t->failed)
		return NSOCK_CLOSED;
	if(len == 0)
		return NSOCK_WOULD_BLOCK;
	net_tls_lock();
	int res = handshake_step(t);
	if(res == NSOCK_WOULD_BLOCK && t->ready) {
		if(t->blocked_len && len > t->blocked_len)
			len = t->blocked_len;
		int r = mbedtls_ssl_write(&t->ssl, data, len);
		t->blocked_len = would_block(r) ? len : 0;
		if(r > 0)
			res = r;
		else
			res = would_block(r) ? NSOCK_WOULD_BLOCK : fail(t, r);
	}
	net_tls_unlock();
	return res;
}

bool net_tls_ready(const struct net_tls* t) {
	return t && t->ready;
}

bool net_tls_plaintext(const struct net_tls* t) {
	return t && t->plaintext;
}

const char* net_tls_error(const struct net_tls* t) {
	return t ? t->error : "";
}

static void conf_release(struct server_conf* c) {
	if(c && --c->refs == 0) {
		mbedtls_ssl_config_free(&c->conf);
		mbedtls_x509_crt_free(&c->chain);
		mbedtls_pk_free(&c->key);
		free(c);
	}
}

void net_tls_socket_closed(struct net_tls* t) {
	if(t)
		t->fd = NSOCK_INVALID;
}

void net_tls_free(struct net_tls* t) {
	if(!t)
		return;
	net_tls_lock();
	if(t->ready && !t->failed && t->fd != NSOCK_INVALID)
		mbedtls_ssl_close_notify(&t->ssl); /* best effort */
	mbedtls_ssl_free(&t->ssl);
	conf_release(t->sconf);
	net_tls_unlock();
	free(t);
}

/* --------------------------------------------------------------- server */

/* a new server_conf from the files, or NULL with err filled */
static struct server_conf* load_conf(const char* cert_file,
									 const char* key_file, char* err,
									 size_t err_size) {
	struct server_conf* c = calloc(1, sizeof(*c));
	if(!c) {
		snprintf(err, err_size, "out of memory");
		return NULL;
	}
	mbedtls_ssl_config_init(&c->conf);
	mbedtls_x509_crt_init(&c->chain);
	mbedtls_pk_init(&c->key);
	c->refs = 1;

	size_t len;
	unsigned char* pem = read_file(cert_file, &len);
	int r = pem ? mbedtls_x509_crt_parse(&c->chain, pem, len) : -1;
	free(pem);
	if(r != 0) {
		snprintf(err, err_size, "cannot read the certificate %s", cert_file);
		conf_release(c);
		return NULL;
	}
	pem = read_file(key_file, &len);
#if MBEDTLS_VERSION_MAJOR < 4
	r = pem ? mbedtls_pk_parse_key(&c->key, pem, len, NULL, 0,
								   mbedtls_ctr_drbg_random, &drbg)
			: -1;
#else
	r = pem ? mbedtls_pk_parse_key(&c->key, pem, len, NULL, 0) : -1;
#endif
	if(pem) {
		memset(pem, 0, len); /* the private key */
		free(pem);
	}
	if(r != 0) {
		snprintf(err, err_size, "cannot read the key %s", key_file);
		conf_release(c);
		return NULL;
	}
	if(mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_SERVER,
								   MBEDTLS_SSL_TRANSPORT_STREAM,
								   MBEDTLS_SSL_PRESET_DEFAULT)
		   != 0
	   || mbedtls_ssl_conf_own_cert(&c->conf, &c->chain, &c->key) != 0) {
		snprintf(err, err_size, "certificate and key do not fit");
		conf_release(c);
		return NULL;
	}
	set_rng(&c->conf);
	return c;
}

struct net_tls_server* net_tls_server_load(const char* cert_file,
										   const char* key_file, char* err,
										   size_t err_size) {
	if(!init_ok) {
		snprintf(err, err_size, "%s", last_error);
		return NULL;
	}
	struct net_tls_server* s = calloc(1, sizeof(*s));
	if(!s) {
		snprintf(err, err_size, "out of memory");
		return NULL;
	}
	snprintf(s->cert_file, sizeof(s->cert_file), "%s", cert_file);
	snprintf(s->key_file, sizeof(s->key_file), "%s", key_file);
	if(!net_tls_server_reload(s, true)) {
		snprintf(err, err_size, "%s", last_error);
		free(s);
		return NULL;
	}
	return s;
}

bool net_tls_server_reload(struct net_tls_server* s, bool force) {
	time_t cm = file_mtime(s->cert_file), km = file_mtime(s->key_file);
	if(!force && cm == s->cert_mtime && km == s->key_mtime)
		return false;
	net_tls_lock();
	struct server_conf* c = load_conf(s->cert_file, s->key_file, last_error,
									  sizeof(last_error));
	if(c) {
		conf_release(s->current); /* sessions on it keep it alive */
		s->current = c;
		s->cert_mtime = cm;
		s->key_mtime = km;
	}
	net_tls_unlock();
	return c != NULL;
}

void net_tls_server_free(struct net_tls_server* s) {
	if(!s)
		return;
	net_tls_lock();
	conf_release(s->current);
	net_tls_unlock();
	free(s);
}
