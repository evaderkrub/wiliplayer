/* tjpgdcnf.h — TJpgDec configuration for the FreeWili 2 movie player. */

#define JD_SZBUF        512   /* input stream read unit (bytes) */
#define JD_FORMAT       1     /* output: 1 = RGB565 */
#define JD_USE_SCALE    1     /* enable output scaling (jd_decomp scale arg) */
#define JD_TBLCLIP      1     /* faster saturation via 1KB table */
#define JD_FASTDECODE   2     /* table-driven huffman decode (needs ~6KB more work area) */
