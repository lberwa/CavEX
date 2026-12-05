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

#ifndef TEST_CERTS_H
#define TEST_CERTS_H

/* For the TLS tests only (test_tls, test_lobby): never use these keys for
 * anything real. */

/* test certificates (made with openssl): a test CA, a server certificate
 * for "localhost" valid 2025-2120, and the same name valid 2000-2001; the
 * CA is valid from 1990 */
static const char test_ca[] =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBiDCCAS2gAwIBAgIUZw1BKuURM2Zppkj7qm5s9REBnBEwCgYIKoZIzj0EAwIw\n"
	"GDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTAgFw05MDAxMDEwMDAwMDBaGA8yMTIw\n"
	"MDEwMTAwMDAwMFowGDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTBZMBMGByqGSM49\n"
	"AgEGCCqGSM49AwEHA0IABNwe6xM+KycuWWWZh+rVoRi2k93Z1/I59LDmEBp7gG2U\n"
	"cWlEBNBa9IkkNzZIJO6oc6c6a1qWkfVzGouLg9uZlmujUzBRMB0GA1UdDgQWBBTF\n"
	"aQGZCYr1VKPmhfJqvuYQsn0DDzAfBgNVHSMEGDAWgBTFaQGZCYr1VKPmhfJqvuYQ\n"
	"sn0DDzAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0kAMEYCIQDhyXc2ZVIU\n"
	"+LbcGugjgjQDwk7zSuiZw87KTufjJfh7cgIhALNshUNCOOxQszQstxxKm8FHniv4\n"
	"N+49r3dK4fbDmoef\n"
	"-----END CERTIFICATE-----\n";

static const char test_srv[] =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBuDCCAV2gAwIBAgIUPvds4J4dCuNfsknEtjwTaAHNjWUwCgYIKoZIzj0EAwIw\n"
	"GDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTAgFw0yNTAxMDEwMDAwMDBaGA8yMTIw\n"
	"MDEwMTAwMDAwMFowFDESMBAGA1UEAwwJbG9jYWxob3N0MFkwEwYHKoZIzj0CAQYI\n"
	"KoZIzj0DAQcDQgAEcLIywxmM93ENGvJNpWyBochFPgZNdkIfw+diDOFwwsOQ+08X\n"
	"jZZ42G43n3DDFOXqUMSXoW3ilYA6JikeOphksKOBhjCBgzAUBgNVHREEDTALggls\n"
	"b2NhbGhvc3QwCQYDVR0TBAIwADALBgNVHQ8EBAMCB4AwEwYDVR0lBAwwCgYIKwYB\n"
	"BQUHAwEwHQYDVR0OBBYEFF0yLF2YLfnFl/xRr3dmv5AaVFd4MB8GA1UdIwQYMBaA\n"
	"FMVpAZkJivVUo+aF8mq+5hCyfQMPMAoGCCqGSM49BAMCA0kAMEYCIQD+B/pnZgUr\n"
	"hw461mq6Lz53rDk/nBEcSyeJP6knb4RihgIhAPmpPIkvSXvNSHDMxtCEmnoIlkWE\n"
	"5i9dniKGkwrUsD6E\n"
	"-----END CERTIFICATE-----\n";

static const char test_srv_key[] =
	"-----BEGIN EC PRIVATE KEY-----\n"
	"MHcCAQEEIJbvNcvG6yrvAXxW1k/wGgZF9n2xrxt4k07eviQOJpFCoAoGCCqGSM49\n"
	"AwEHoUQDQgAEcLIywxmM93ENGvJNpWyBochFPgZNdkIfw+diDOFwwsOQ+08XjZZ4\n"
	"2G43n3DDFOXqUMSXoW3ilYA6JikeOphksA==\n"
	"-----END EC PRIVATE KEY-----\n";

static const char test_old[] =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBtTCCAVugAwIBAgIUPvds4J4dCuNfsknEtjwTaAHNjWYwCgYIKoZIzj0EAwIw\n"
	"GDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTAeFw0wMDAxMDEwMDAwMDBaFw0wMTAx\n"
	"MDEwMDAwMDBaMBQxEjAQBgNVBAMMCWxvY2FsaG9zdDBZMBMGByqGSM49AgEGCCqG\n"
	"SM49AwEHA0IABHCyMsMZjPdxDRryTaVsgaHIRT4GTXZCH8PnYgzhcMLDkPtPF42W\n"
	"eNhuN59wwxTl6lDEl6Ft4pWAOiYpHjqYZLCjgYYwgYMwFAYDVR0RBA0wC4IJbG9j\n"
	"YWxob3N0MAkGA1UdEwQCMAAwCwYDVR0PBAQDAgeAMBMGA1UdJQQMMAoGCCsGAQUF\n"
	"BwMBMB0GA1UdDgQWBBRdMixdmC35xZf8Ua93Zr+QGlRXeDAfBgNVHSMEGDAWgBTF\n"
	"aQGZCYr1VKPmhfJqvuYQsn0DDzAKBggqhkjOPQQDAgNIADBFAiBH5PtaQCv5O9fO\n"
	"bahFmVcFN4AMjFiZylZe+SOruqQHVgIhAJ+XO+hU0XhtAvqL1LSM6jt3VPgMKVty\n"
	"dA6bCgy20oqJ\n"
	"-----END CERTIFICATE-----\n";

#endif
