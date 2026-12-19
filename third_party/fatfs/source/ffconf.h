/*---------------------------------------------------------------------------/
/  Configurations of FatFs Module (R0.16) for CardputerOS
/  (upstream defaults documented in documents/doc/config.html of ff16.zip;
/   values changed for CardputerOS are marked "CZ:")
/---------------------------------------------------------------------------*/

#define FFCONF_DEF	80386	/* Revision ID */

/*---------------------------------------------------------------------------/
/ Function Configurations
/---------------------------------------------------------------------------*/

#define FF_FS_READONLY	0
#define FF_FS_MINIMIZE	0
#define FF_USE_FIND		0
#define FF_USE_MKFS		1	/* CZ: cz_fat_mkfs() (format card / RAM disk) */
#define FF_USE_FASTSEEK	0
#define FF_USE_EXPAND	0
#define FF_USE_CHMOD	0
#define FF_USE_LABEL	1	/* CZ: volume label in mount info */
#define FF_USE_FORWARD	0
#define FF_USE_STRFUNC	0
#define FF_PRINT_LLI	0
#define FF_PRINT_FLOAT	0
#define FF_STRF_ENCODE	0

/*---------------------------------------------------------------------------/
/ Locale and Namespace Configurations
/---------------------------------------------------------------------------*/

#define FF_CODE_PAGE	437	/* CZ: US OEM code page for 8.3 names (LFN carries Unicode) */

#define FF_USE_LFN		2	/* CZ: LFN with the working buffer on the stack (~0.6 KiB) */
#define FF_MAX_LFN		255

#define FF_LFN_UNICODE	2	/* CZ: UTF-8 API (TCHAR = char) */

#define FF_LFN_BUF		255
#define FF_SFN_BUF		12

#define FF_FS_RPATH		0	/* the VFS normalises paths itself */
#define FF_PATH_DEPTH	10

/*---------------------------------------------------------------------------/
/ Drive/Volume Configurations
/---------------------------------------------------------------------------*/

#define FF_VOLUMES		4	/* CZ: up to 4 mounted FAT volumes ("0:".."3:") */
#define FF_STR_VOLUME_ID	0
#define FF_VOLUME_STRS		"RAM","NAND","CF","SD","SD2","USB","USB2","USB3"
#define FF_MULTI_PARTITION	0	/* partitions are separate block devices (sd0p1...) */
#define FF_MIN_SS		512
#define FF_MAX_SS		512
#define FF_LBA64		0
#define FF_MIN_GPT		0x10000000
#define FF_USE_TRIM		0

/*---------------------------------------------------------------------------/
/ System Configurations
/---------------------------------------------------------------------------*/

#define FF_FS_TINY		0
#define FF_FS_EXFAT		1	/* CZ: SDXC cards (64 GiB+) ship exFAT formatted */
#define FF_FS_NORTC		0	/* get_fattime() from cz_wallclock() (fs/fs_fat.c) */
#define FF_NORTC_MON	1
#define FF_NORTC_MDAY	1
#define FF_NORTC_YEAR	2025
#define FF_FS_CRTIME	0
#define FF_FS_NOFSINFO	0
#define FF_FS_LOCK		24	/* CZ: refuse conflicting opens of the same file */
#define FF_FS_REENTRANT	0	/* cooperative kernel: the VFS holds one mutex */
#define FF_FS_TIMEOUT	1000

/*--- End of configuration options ---*/
