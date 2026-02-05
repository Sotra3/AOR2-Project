#include <stdint.h>

static inline void outb(uint16_t port, uint8_t value) {
    asm volatile ("outb %0, %1" :: "a"(value), "Nd"(port) : "memory");
}

static inline uint8_t inb(uint16_t port) {
    uint8_t value;
    asm volatile ("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

void __attribute__((noreturn))
__attribute__((section(".start")))
_start(void) {
    uint16_t port = 0xE9;
    

    for (char c = (char)inb(port); c != '\n'; c = (char)inb(port)) {
        outb(port, '[');
        outb(port, 'v');
        outb(port, 'm');
        outb(port, '0' + VM_ID);
        outb(port, ']');
        outb(port, ' ');
        outb(port, c);
    }

    //outb(port, '\n');
    //outb(port, '\n');
    //outb(port, '\n');
    //outb(port, '0' + VM_ID);
    //outb(port, '\n');
    //outb(port, '\n');
    outb(port, '\n');
    for (;;)
        asm volatile ("hlt");
}