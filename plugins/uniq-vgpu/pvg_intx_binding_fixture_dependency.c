/* Test-only dependency exporting an existing optional private getter. */
int qmac_intx_fixture_dependency(void) { return 1; }
void *qmu_get_private_guest_ram_region_v1(void) { return 0; }
