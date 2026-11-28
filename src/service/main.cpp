#include <windows.h>
#include <winternl.h>

// This Windows SDK defines NTSTATUS in winternl.h and omits PNTSTATUS.
// WinFsp's user-mode header uses PNTSTATUS, so provide it before that include.
#ifndef PNTSTATUS
typedef NTSTATUS* PNTSTATUS;
#endif

#include <winfsp/winfsp.h>

// Sprint 0 process entry. The SCM host and --console runner arrive in Sprint 3.
int main() {
    FSP_FSCTL_VOLUME_PARAMS params = {};
    params.SectorSize = 4096;
    params.SectorsPerAllocationUnit = 1;
    params.VolumeCreationTime = 1;
    params.VolumeSerialNumber = 1;
    params.FileInfoTimeout = 1000;

    if (params.SectorSize != 4096 || params.VolumeSerialNumber == 0 || params.VolumeCreationTime == 0) {
        return 1;
    }
    if (params.SectorsPerAllocationUnit != 1 || params.FileInfoTimeout != 1000) {
        return 1;
    }
    return 0;
}
