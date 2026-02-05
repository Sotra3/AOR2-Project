all: guest0.img guest1.img guest2.img mini_hypervisor

mini_hypervisor: mini_hypervisor.c
	gcc mini_hypervisor.c -o mini_hypervisor

guest0.img: guest0.o
	ld -T guest.ld guest0.o -o guest0.img

guest1.img: guest1.o
	ld -T guest.ld guest1.o -o guest1.img

guest2.img: guest2.o
	ld -T guest.ld guest2.o -o guest2.img

guest0.o: guest.c
	gcc -m64 -ffreestanding -fno-pic -c -o guest0.o guest.c -DVM_ID=0

guest1.o: guest.c
	gcc -m64 -ffreestanding -fno-pic -c -o guest1.o guest.c -DVM_ID=1

guest2.o: guest.c
	gcc -m64 -ffreestanding -fno-pic -c -o guest2.o guest.c -DVM_ID=2

clean:
	rm -f mini_hypervisor guest*.o guest*.img