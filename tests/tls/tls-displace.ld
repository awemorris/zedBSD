/*
 * Puts the .tls_displace word right before .tdata (tls-displace.c), so
 * that the TLS segment starts off its own alignment.  Linked with
 * -z norelro, as the word is not read-only after relocation.
 */
SECTIONS
{
	.tls_displace : { KEEP(*(.tls_displace)) }
}
INSERT BEFORE .tdata;
