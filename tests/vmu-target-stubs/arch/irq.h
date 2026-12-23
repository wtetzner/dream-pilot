#ifndef TEST_IRQ_H
#define TEST_IRQ_H
typedef unsigned irq_mask_t;
static inline irq_mask_t arch_irq_disable(void) { return 0; }
static inline void arch_irq_restore(irq_mask_t irq) { (void)irq; }
#endif
