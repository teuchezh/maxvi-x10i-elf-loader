#include "serial.h"
#include "utils.h"

void reset_handler(void) {
	extern int main(int argc, char **argv);
	/* MAXVI X10i test patch: do not print before serial_init(); with a
	 * zeroed .bss send_max is 0 and serial_putc() would wait forever for a
	 * USB IN interrupt that the BootROM has not enabled. */
	main(1, 0);
	return;
}

void undef_handler(void) {
	serial_puts("Undefined instruction exception\n");
	return;
}

void swi_handler(void) {
	serial_puts("SWI exception\n");
	return;
}

void prefetch_abort_handler(void) {
	serial_puts("Prefetch abort exception\n");
	while(1);
	return;
}

void data_abort_handler(void) {
	serial_puts("Data abort exception\n");
	while(1);
	return;
}

void reserved_handler(void) {
	serial_puts("Handled some IRQ that shouldn't exist\n");
	while(1);
	return;
}

void irq_handler(void) {
	serial_puts("Handling IRQ...\n");
	return;
}

void fiq_handler(void) {
	serial_puts("Handled FIQ\n");
//	while(1);
	return;
}
