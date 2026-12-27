#ifndef SUB_PROGRAM_H
#define SUB_PROGRAM_H

#ifdef __cplusplus
extern "C" {
#endif
/* Serialize access, including input preparation and output copying.
   Pass 0 for no argument or 1..65536 UTF-8 bytes without embedded NULs. */
unsigned char *sub_input(void);
int sub_run(unsigned length);
const unsigned char *sub_output(void);
unsigned sub_output_len(void);
#ifdef __cplusplus
}
#endif
#endif
