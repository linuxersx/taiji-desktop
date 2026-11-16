/*
 * pm_catalog.h -- compatibility shim.
 *
 * The catalog implementation lives in src/taiji-mum/data/pm_catalog.cpp and
 * its header is the single source of truth.  This stub keeps the historical
 * "render/pm_catalog.h" include path working without defining a second,
 * conflicting pm::Catalog class (ODR hazard).
 */
#include "../data/pm_catalog.h"
