# Raw DDC/CI on the computers of users

`tools/ddc_host.py` finds the display outputs of a computer and sends the messages of `protocol.md` over them; `tools/silma_update.py` uses it.
A message is a host write of up to 17 bytes behind the address (source byte 0x51 and 16 more), a reply is a plain read. So the
host needs a call that takes a whole message. The monitor calls of Windows itself do not have one (Set VCP with 16 bits only, `protocol.md`).

**Only Linux has been run on a real computer.** The rest is written from the sources below and tested against made-up driver
libraries (`tests/host/test_ddc_host.py`): that proves the C structures, the calls and the protocol over a bad bus, not a driver.

| system | library | write | read | state |
|---|---|---|---|---|
| Linux | i2c-dev, any graphics driver with a DDC bus | write() | read() | run on boards (`protocol.md`) |
| Windows, NVIDIA | nvapi64.dll of the driver | NvAPI_I2CWrite, 0x51 as its register address: with one it may refuse more than 16 bytes of data, and a full message has 16 | NvAPI_I2CRead at 0x6F without a register address | made-up library |
| Windows, AMD | atiadlxx.dll of the driver | ADL_Display_DDCBlockAccess_Get, 6E and the message, nothing back | the same call with the one byte 6F and room for the reply | made-up library |
| Windows, Intel | - | - | - | not in the tool: Intel's header may be used "solely for use on Intel platforms", which does not go with the GPL (`CONTRIBUTING.md`) |
| macOS, Apple chip | IOKit, calls Apple does not document | IOAVServiceWriteI2C, chip address 0x37, 0x51 as its data address | IOAVServiceReadI2C, data address 0 | made-up library |
| macOS, Intel chip | - | - | - | not in the tool |

| key | fact |
|---|---|
| UP.H.NV | nvapi_QueryInterface(number) gives each call. NV_I2C_INFO version 3 has 64 bytes, NV_EDID version 3 has 272; version = size + (number << 16); i2cSpeed = 0xFFFF, i2cSpeedKhz 0 = the driver's default. The display is one bit of NvAPI_GetAssociatedDisplayOutputId |
| UP.H.AMD | The library asks for the memory of its display list through a callback. AdapterInfo has 1572 bytes under Windows, ADLDisplayInfo 552, ADLDisplayEDIDData 288. A result below 0 is an error, 1 to 4 are not |
| UP.H.MAC | One DCPAVServiceProxy for each output, a display outside has the property Location = External. The built-in HDMI socket of some Macs is behind a converter (its parent has EPICProviderClass = AppleDCPMCDP29XX), which takes DDC/CI at 0xB7 |
| UP.H.SUBREAD | A reply survives a host that sends one byte before it reads it. A Mac may do so in every DDC/CI read: its call has a data address, and with 0 it reads an EDID from the start. 0x51 and 0x00, the byte and the read in one transfer or in two: every reply good, as with a plain read. Measured with Get VCP on the PCB800869 (HDMI), not with a Mac |
| UP.H.PICK | Without `--bus` the tool talks only to the one display whose EDID has Silma's maker letters. No message goes to another display unless the person names its number |
| UP.H.TRUST | No result of a driver call is taken as the state of the board: a message may be lost with "good" as the result, arrive with an error, or arrive twice. The upload asks the board (UP.T.IDEM, UP.T.VERIFY, UP.T.LOST) |

The structure sizes and offsets are those gcc gives for the headers above on a 64-bit system; the host test holds the tool to them.

## Open facts

| id | question | test |
|---|---|---|
| OF-UP-HOSTS | Does an update run on a real Windows computer with NVIDIA, with AMD, and on a Mac? How long does it take? | `list`, then `info`, then `upload`, on a computer of each kind |
