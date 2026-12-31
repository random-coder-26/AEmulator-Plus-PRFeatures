"""Build a diagnostic QCDX SSDT from the RM820 9903 DSDT in a raw disk."""
import argparse
import hashlib
import struct
from pathlib import Path


def package(body):
    length = len(body) + 3
    return bytes([128 | (length & 15), (length >> 4) & 255, length >> 12]) + body


def device(body):
    return b'[\x82' + package(body)


def resources(body):
    # Keep identification and _CRS, drop references to phone power providers.
    dep = body.index(b'\x08_DEP')
    return device(body[:dep] + body[body.index(b'\x14', dep):])


def display_resources(gpu):
    """Match the MSM8960 miniport's two parallel resource lists to virt."""
    crs = gpu.index(b'\x14G\r_CRS')
    resi = gpu.index(b'\x14H#RESI')
    engines = gpu.index(b'\x14GkENGS')
    # The PMIC GPIO provider PM01 does not exist on virt. Drop the panel
    # reset pin from both _CRS and RESI so subsequent indices still match.
    descriptors = gpu[gpu.index(b'\x86\x09\x00\x01'):resi - 5]
    gpio = descriptors.index(b'\x8c\x20\x00')
    if b'PM01' not in descriptors[gpio:gpio + 35]:
        raise ValueError('Unexpected GPIO descriptor')
    descriptors = descriptors[:gpio] + descriptors[gpio + 35:]
    # Use the first 4 MiB of the reserved QCDX pool instead of physical
    # 0x80400000, which is outside the 1 GiB virt RAM window.
    descriptors = descriptors.replace(struct.pack('<I', 0x80400000), struct.pack('<I', 0x40300000))
    buffer = b'\x11' + package(b'\x0a' + bytes([len(descriptors)]) + descriptors)
    crs_method = b'\x14' + package(b'_CRS\0\x08RBUF' + buffer + b'\xa4RBUF')
    names = gpu[gpu.index(b'\x11\x0a\x02\x00\x12\x1f'):engines - 5]
    reset = b'\x12&\x03\rRESOURCE\0\rDSI_PANEL_RESET\0\rDISPLAY\0'
    if names.count(reset) != 1:
        raise ValueError('Unexpected RESI layout')
    names = bytes([names[0] - 1]) + names[1:].replace(reset, b'')
    resi_method = b'\x14' + package(b'RESI\0\x08RINF\x12' + package(names) + b'\xa4RINF')
    return gpu[:crs] + crs_method + resi_method + gpu[engines:]


def graphics_power(gpu):
    """Expose just F0 on virt, where no phone PEP manages GPU power."""
    start = gpu.index(b'PMCL') - 4
    end = gpu.index(b'_ROM', start) - 4
    method = gpu[start:end]
    # PMCL returns a package of components. Only change the graphics
    # component and rebuild all enclosing AML package lengths.
    header = b'PMCL\0\x08RBUF'
    ret = b'\xa4RBUF'
    if method[4:14] != header or not method.endswith(ret):
        raise ValueError('Unexpected PMCL method')
    components = method[18:-len(ret)]
    first = components[9:181]
    states = first.index(b'\x12O\x05\x04\rFSTATE_SET')
    prefix = first[:states]
    count = b'\n\x03\0'
    if b'GRAPHICS_F_STATES\0' not in prefix or not prefix.endswith(count):
        raise ValueError('Unexpected graphics component')
    # One state, default index zero. The FSTATE_SET package includes
    # the name and the original ALL_ON descriptor.
    off = first.index(b'\x12\x1a\x06\rFSTATE\0\x01\rCLK_OFF')
    f0 = b'\x02' + first[states + 4:off]
    graphics = prefix[:-len(count)] + b'\n\x01\0\x12' + package(f0)
    components = components[:6] + b'\x12' + package(graphics) + components[181:]
    body = header + b'\x12' + package(components) + ret
    return gpu[:start] + b'\x14' + package(body) + gpu[end:]


def panel(disk, touch=True):
    with disk.open('rb') as source:
        source.seek(54566912)
        dsdt = source.read(74750)
    # The AML byte ranges below apply only to this exact compilation.
    if hashlib.sha256(dsdt).hexdigest() != '3c0b7b65d4e9dea8c41face45d282dc98af9bd4cf6a9c36f666c23399d5709cb':
        raise ValueError('Unsupported DSDT, expected the RM820 9903 retail image')
    gpu = dsdt[46896:61920].split(b'\x08_DOD')[0]
    gpu = (gpu[:gpu.index(b'\x08_DEP')] + b'\x08_DEP\x12\x0c\x01\\._SB_SMMU'
           + gpu[gpu.index(b'\x14G\r_CRS'):])
    devices = dsdt[46499:46891] + device(display_resources(graphics_power(gpu))) + dsdt[61920:61967]
    if touch:
        devices += (dsdt[63862:63976] + resources(dsdt[65320:65408])  # GIO0, I2C3
                    + resources(dsdt[64960:65316].split(b'\x08PGID')[0]))  # TCH1
    table = bytearray(b'SSDT' + bytes(6) + b'QEMU  RM820   ' + dsdt[24:36]
                      + b'\x10' + package(b'\\_SB_' + devices))
    struct.pack_into('<I', table, 4, len(table))
    table[8] = 2
    table[9] = -sum(table) % 256
    return table


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('disk', type=Path)
    cli.add_argument('output', type=Path)
    cli.add_argument('--usb', action='store_true', help='Omit native touch for the RX100 binary')
    args = cli.parse_args()
    data = panel(args.disk, touch=not args.usb)
    with args.output.open('xb') as out:
        out.write(data)

