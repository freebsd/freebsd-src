#define	__strchrnul_aarch64	__strchrnul
#include "aarch64/strchrnul.S"

.weak strchrnul
.equ strchrnul, __strchrnul
