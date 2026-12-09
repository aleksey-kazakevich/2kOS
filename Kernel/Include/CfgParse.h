#pragma once

#include <Types.h>

/*
 * Run user-space cfgparse to parse a config file.
 * FilePath: path to the config file (must be accessible via VFS)
 * Key: if not NULL, return only the value for this key
 * OutBuf: buffer to store the result
 * OutSize: size of OutBuf
 * Returns SUCCESS or error code.
 */
INT CfgParseRun(CONST CHAR *FilePath, CONST CHAR *Key,
                CHAR *OutBuf, UINT32 OutSize);