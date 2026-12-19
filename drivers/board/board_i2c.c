/* I2C helpers with retries for the board devices (m5ioe1, RX8130, BQ27220). */
#include "board_priv.h"

bool board_i2c_available(void)
{
    return CZ_HAVE(cz_i2c_write) && CZ_HAVE(cz_i2c_write_read);
}

int board_i2c_wr(u8 addr, const u8 *buf, size_t len)
{
    if (!board_i2c_available())
        return -CZ_ENODEV;
    int r = -CZ_EIO;
    for (int i = 0; i < BOARD_I2C_RETRIES; i++) {
        r = cz_i2c_write(addr, buf, len);
        if (r == 0)
            return 0;
        cz_sleep_ms(1);
    }
    return r;
}

int board_i2c_wr8(u8 addr, u8 reg, u8 val)
{
    u8 b[2] = { reg, val };
    return board_i2c_wr(addr, b, 2);
}

int board_i2c_rd(u8 addr, u8 reg, u8 *buf, size_t len)
{
    if (!board_i2c_available())
        return -CZ_ENODEV;
    int r = -CZ_EIO;
    for (int i = 0; i < BOARD_I2C_RETRIES; i++) {
        r = cz_i2c_write_read(addr, &reg, 1, buf, len);
        if (r == 0)
            return 0;
        cz_sleep_ms(1);
    }
    return r;
}
