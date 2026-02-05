#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/kvm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <pthread.h>

#define GUEST_START_ADDR 0x0 // Početna adresa za učitavanje gosta

// PDE bitovi
#define PDE64_PRESENT (1u << 0)
#define PDE64_RW (1u << 1)
#define PDE64_USER (1u << 2)
#define PDE64_PS (1u << 7)

// CR4 i CR0
#define CR0_PE (1u << 0)
#define CR0_PG (1u << 31)
#define CR4_PAE (1u << 5)

#define EFER_LME (1u << 8)
#define EFER_LMA (1u << 10)

struct hv_config {
  unsigned int mem_mb;
  unsigned int page_size;
  int guest_counter;
  char **guest_paths;
};

struct vm {
  int kvm_fd;
  int vm_fd;
  int vcpu_fd;
  char *mem;
  size_t mem_size;
  struct kvm_run *run;
  int run_mmap_size;
};

int vm_init(struct vm *v, size_t mem_size) {
  struct kvm_userspace_memory_region region;

  memset(v, 0, sizeof(*v));
  v->kvm_fd = v->vm_fd = v->vcpu_fd = -1;
  v->mem = MAP_FAILED;
  v->run = MAP_FAILED;
  v->run_mmap_size = 0;
  v->mem_size = mem_size;

  v->kvm_fd = open("/dev/kvm", O_RDWR);
  if (v->kvm_fd < 0) {
    perror("open /dev/kvm");
    return -1;
  }

  /*int api = ioctl(v->kvm_fd, KVM_GET_API_VERSION,
                  0); 
  if (api != KVM_API_VERSION) {
    printf("KVM API mismatch: kernel=%d headers=%d\n", api, KVM_API_VERSION);
    return -1;
  } Proverava da li je verzija KVM API-ja kompatibilna,moze se izostaviti*/ 

  v->vm_fd = ioctl(v->kvm_fd, KVM_CREATE_VM, 0);
  if (v->vm_fd < 0) {
    perror("KVM_CREATE_VM");
    return -1;
  }

  v->mem = mmap(NULL, mem_size, PROT_READ | PROT_WRITE,
                MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (v->mem == MAP_FAILED) {
    perror("mmap mem");
    return -1;
  }

  region.slot = 0;
  region.flags = 0;
  region.guest_phys_addr = 0;
  region.memory_size = v->mem_size;
  region.userspace_addr = (uintptr_t)v->mem;
  if (ioctl(v->vm_fd, KVM_SET_USER_MEMORY_REGION, &region) < 0) {
    perror("KVM_SET_USER_MEMORY_REGION");
    return -1;
  }

  v->vcpu_fd = ioctl(v->vm_fd, KVM_CREATE_VCPU, 0);
  if (v->vcpu_fd < 0) {
    perror("KVM_CREATE_VCPU");
    return -1;
  }

  v->run_mmap_size = ioctl(v->kvm_fd, KVM_GET_VCPU_MMAP_SIZE, 0);
  if (v->run_mmap_size <= 0) {
    perror("KVM_GET_VCPU_MMAP_SIZE");
    return -1;
  }

  v->run = mmap(NULL, v->run_mmap_size, PROT_READ | PROT_WRITE, MAP_SHARED,
                v->vcpu_fd, 0);
  if (v->run == MAP_FAILED) {
    perror("mmap kvm_run");
    return -1;
  }

  return 0;
}

void vm_destroy(struct vm *v) { // cleanup
  if (v->run && v->run != MAP_FAILED) {
    munmap(v->run, (size_t)v->run_mmap_size);
    v->run = MAP_FAILED;
  }

  if (v->mem && v->mem != MAP_FAILED) {
    munmap(v->mem, v->mem_size);
    v->mem = MAP_FAILED;
  }

  if (v->vcpu_fd >= 0) {
    close(v->vcpu_fd);
    v->vcpu_fd = -1;
  }

  if (v->vm_fd >= 0) {
    close(v->vm_fd);
    v->vm_fd = -1;
  }

  if (v->kvm_fd >= 0) {
    close(v->kvm_fd);
    v->kvm_fd = -1;
  }
}

static void setup_segments_64(struct kvm_sregs *sregs) {
  struct kvm_segment code = {
      .base = 0,
      .limit = 0xffffffff,
      .present = 1, // Prisutan ili učitan u memoriji
      .type = 11,   // Code: execute, read, accessed
      .dpl = 0,     // Descriptor Privilege Level: 0 (0, 1, 2, 3)
      .db = 0,      // Default size - ima vrednost 0 u long modu
      .s = 1,       // Code/data tip segmenta
      .l = 1,       // Long mode - 1
      .g = 1,       // 4KB granularnost
  };
  struct kvm_segment data = code;
  data.type = 3; // Data: read, write, accessed
  data.l = 0;

  sregs->cs = code;
  sregs->ds = sregs->es = sregs->fs = sregs->gs = sregs->ss = data;
}

// Omogucavanje long moda.
static void setup_long_mode(struct vm *v, struct kvm_sregs *sregs, unsigned int mem_size, unsigned int page_size) {
  // Postavljanje 4 nivoa ugnjezdavanja.
  // Svaka tabela stranica ima 512 ulaza, a svaki ulaz je veličine 8B.
  // Odatle sledi da je veličina tabela stranica 4KB. 
  // Ove tabele moraju da budu poravnate na 4KB.
  uint64_t page = 0;
  uint64_t pml4_addr = 0x1000; // Adrese su proizvoljne.
  uint64_t *pml4 = (void *)(v->mem + pml4_addr);

  uint64_t pdpt_addr = 0x2000;
  uint64_t *pdpt = (void *)(v->mem + pdpt_addr);

  uint64_t pd_addr = 0x3000;
  uint64_t *pd = (void *)(v->mem + pd_addr);

  uint64_t pt_addr = 0x4000;
  uint64_t *pt = (void *)(v->mem + pt_addr);

  pml4[0] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pdpt_addr;
  pdpt[0] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pd_addr;

  if (page_size == 4) {
    for (int i = 0; i < 2 * mem_size / page_size; i++) {
      pd[i] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pt_addr;
      pt = (void *)(v->mem + pt_addr);

      for (int j = 0; j < 512; j++) {
        pt[j] = page | PDE64_PRESENT | PDE64_RW | PDE64_USER;
        page += 0x1000;
      }
      pt_addr += 0x1000;//pomera adresu za po 4 KB
    }
  }

  else {
    for (int i = 0; i < mem_size / page_size; i++) {
      pd[i] = page | PDE64_PRESENT | PDE64_RW | PDE64_USER | PDE64_PS;
      page += (1u << 21);//pomeram za 2 MB, sledeca stranica
    }
  }

  // Registar koji ukazuje na PML4 tabelu stranica. Odavde kreće mapiranje VA u
  // PA.
  sregs->cr3 = pml4_addr;
  sregs->cr4 = CR4_PAE; // "Physical Address Extension" mora biti 1 za long mode.
  sregs->cr0 = CR0_PE | CR0_PG; // Postavljanje "Protected Mode" i "Paging"
  sregs->efer =EFER_LME | EFER_LMA; // Postavljanje  "Long Mode Active" i "Long Mode Enable"

  // Inicijalizacija segmenata za 64-bitni mod rada.
  setup_segments_64(sregs);
}

int load_guest_image(struct vm *v, const char *image_path, uint64_t load_addr) {
  FILE *f = fopen(image_path, "rb");
  if (!f) {
    perror("Failed to open guest image");
    return -1;
  }

  if (fseek(f, 0, SEEK_END) < 0) {
    perror("Failed to seek to end of guest image");
    fclose(f);
    return -1;
  }

  long fsz = ftell(f);
  if (fsz < 0) {
    perror("Failed to get size of guest image");
    fclose(f);
    return -1;
  }
  rewind(f);

  if ((uint64_t)fsz > v->mem_size - load_addr) {
    printf("Guest image is too large for the VM memory\n");
    fclose(f);
    return -1;
  }

  if (fread((uint8_t *)v->mem + load_addr, 1, (size_t)fsz, f) != (size_t)fsz) {
    perror("Failed to read guest image");
    fclose(f);
    return -1;
  }
  fclose(f);

  return 0;
}

int parse_arguments(int argc, char *argv[], struct hv_config *cfg) {

  int opt;
  static struct option long_opts[] = {{"memory", required_argument, 0, 'm'},
                                      {"page", required_argument, 0, 'p'},
                                      {"guest", required_argument, 0, 'g'},
                                      {0, 0, 0, 0}};

  // Podrazumevane vrednosti

  cfg->mem_mb = 2u;
  cfg->page_size = 4u;
  cfg->guest_counter = 0;
  cfg->guest_paths = NULL;

  while ((opt = getopt_long(argc, argv, "m:p:g:", long_opts, NULL)) != -1) {
    switch (opt) {
    case 'm':
      cfg->mem_mb = (unsigned int)strtoul(optarg, NULL, 10);
      if (cfg->mem_mb != 2 && cfg->mem_mb != 4 && cfg->mem_mb != 8) {
        fprintf(stderr, "Nevalidna vrednost za --memory: 2, 4 ili 8 (MB)\n");
        return 1;
      }
      break;
    case 'p':
      cfg->page_size = atoi(optarg);
      if (cfg->page_size != 4 && cfg->page_size != 2) {
        fprintf(stderr, "Nevalidna vrednost za --page: 4 (KB) ili 2 (MB)\n");
        return 1;
      }
      break;
     case 'g':
            cfg->guest_paths = &argv[optind - 1];
            cfg->guest_counter = 1;
            
            while (optind < argc && argv[optind][0] != '-') {
                cfg->guest_counter++;
                optind++;
            }
            break;
            default:
      fprintf(stderr,"Koriscenje: %s --memory <2|4|8> --page <4|2> --guest <putanja1> "
        "[putanja2 ...]\n",argv[0]);
        return 1;
    }
  }

  if (cfg->guest_paths == NULL) {
    fprintf(stderr, "Morate navesti putanju do gosta (--guest)\n");
    return 1;
  }

  printf("Hypervisor:\n");
  printf("memory: %u MB\n", cfg->mem_mb);
  printf("page: %u %s\n", cfg->page_size,(cfg->page_size == 2 ? "MB" : "KB"));
  printf("guests (%d):\n", cfg->guest_counter);

  for (int i = 0; i < cfg->guest_counter; i++) {
      printf("%s\n", cfg->guest_paths[i]);
    }
    
    printf("\n");

  return 0;
}

struct hv_config cfg;

void *guest_thread(void *arg) {
    int id = *(int *)arg;

    struct vm v;
    struct kvm_sregs sregs;
    struct kvm_regs regs;
    int stop = 0;
    int ret = 0;
    FILE *img;

  if (vm_init(&v, cfg.mem_mb * 1024u * 1024u)) {
    printf("Failed to init the VM\n");
    return NULL;
  }

  if (ioctl(v.vcpu_fd, KVM_GET_SREGS, &sregs) < 0) {
    perror("KVM_GET_SREGS");
    vm_destroy(&v);
    return NULL;
  }

  setup_long_mode(&v, &sregs, cfg.mem_mb, cfg.page_size);

  if (ioctl(v.vcpu_fd, KVM_SET_SREGS, &sregs) < 0) {
    perror("KVM_SET_SREGS");
    vm_destroy(&v);
    return NULL;
  }

  if (load_guest_image(&v, cfg.guest_paths[id], GUEST_START_ADDR) < 0) {
    printf("Failed to load guest image\n");
    vm_destroy(&v);
    return NULL;
  }

  memset(&regs, 0, sizeof(regs));
  regs.rflags = 0x2;
  regs.rip = 0;
  regs.rsp = 2 << 20; // SP raste nadole

  if (ioctl(v.vcpu_fd, KVM_SET_REGS, &regs) < 0) {
    perror("KVM_SET_REGS");
    return NULL;
  }

  while (stop == 0) {

    ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
    if (ret == -1) {
      printf("KVM_RUN failed\n");
      vm_destroy(&v);
      return NULL;
    }

    switch (v.run->exit_reason) {
    case KVM_EXIT_IO:
      if (v.run->io.direction == KVM_EXIT_IO_OUT && v.run->io.port == 0xE9) {
        char *p = (char *)v.run;
        printf("%c", *(p + v.run->io.data_offset));
      } else if (v.run->io.direction == KVM_EXIT_IO_IN &&
                 v.run->io.port == 0xE9) {
        char data;
        scanf("%c", &data);
        char *data_in = (((char *)v.run) + v.run->io.data_offset);
        (*data_in) = data;
      }
      continue;
    case KVM_EXIT_HLT:
      printf("KVM_EXIT_HLT\n");
      stop = 1;
      break;
    case KVM_EXIT_SHUTDOWN:
      printf("Shutdown\n");
      stop = 1;
      break;
    default:
      printf("Default - exit reason: %d\n", v.run->exit_reason);
      break;
    }
  }

  vm_destroy(&v);

  return NULL;
}


int main(int argc, char *argv[]) {
    
    if (parse_arguments(argc, argv, &cfg)) {
        return 1;
    }
    
    pthread_t guests[cfg.guest_counter];
    int guest_ids[cfg.guest_counter];

    for (int i = 0; i < cfg.guest_counter; i++) {
        guest_ids[i] = i;

        if (pthread_create(&guests[i], NULL, guest_thread, &guest_ids[i]) != 0) {
          perror("Failed to create thread");
          return 1;
        }
    }
    
    for (int i = 0; i < cfg.guest_counter; i++) {
      pthread_join(guests[i], NULL);
    }

    return 0;

}
