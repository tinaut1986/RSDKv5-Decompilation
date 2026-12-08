/* vita-elf-create appends its SCE module info (about 4 KiB) right after the code segment, and the data segment starts at
   the next 64 KiB boundary: with the code ending less than that before it the link failed ("segment 1 overlaps"),
   depending only on the code's size. The data segment is moved one 16 KiB step further, always. */
SECTIONS
{
  . = . + 0x4000;
}
INSERT AFTER .eh_frame;
