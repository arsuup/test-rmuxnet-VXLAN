// SPDX-License-Identifier: GPL-2.0-only

#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/mfd/ps4-icc.h>

#include <asm/ps4.h>

#define ICC_MAX_READ_DATA 0xff
#define ICC_MAX_WRITE_DATA 0xf8
#define ICC_REPLY_HEADER_SIZE 0x14

struct ps4_i2c {
	struct i2c_adapter adap;
	u8 data_off;
	u8 err_off;
};

struct icc_i2c_msg {
	u8 code;
	u16 length;
	u8 count;
	struct {
		u8 major;
		u8 length;
		u8 minor;
		u8 count;
		struct {
			u8 length;
			u8 slave_addr;
			u8 reg_addr;
			u8 data[ICC_MAX_WRITE_DATA];
		} xfer;
	} cmd;
} __packed;

static int icc_i2c_smbus_xfer(struct i2c_adapter *adapter, u16 addr,
			      unsigned short flags, char read_write, u8 command,
			      int size, union i2c_smbus_data *data)
{
	struct ps4_i2c *i2c = i2c_get_adapdata(adapter);
	struct icc_i2c_msg msg;
	u8 resultbuf[ICC_REPLY_HEADER_SIZE + ICC_MAX_READ_DATA];
	int data_off = i2c->data_off;
	int err_off = i2c->err_off;
	int ret;

	msg.code = 4;
	msg.count = 1;
	msg.cmd.count = 1;
	msg.cmd.xfer.slave_addr = addr << 1;
	msg.cmd.xfer.reg_addr = command;
	if (read_write == I2C_SMBUS_READ) {
		msg.cmd.major = 1;
		msg.cmd.minor = 1;
		msg.cmd.length = 8;
		msg.cmd.xfer.data[0] = 0;
	} else {
		msg.cmd.major = 2;
		msg.cmd.minor = 2;
	}

	switch (size) {
	case I2C_SMBUS_BYTE_DATA:
		msg.cmd.xfer.length = 1;
		if (read_write == I2C_SMBUS_WRITE) {
			msg.cmd.length = 8;
			msg.cmd.xfer.data[0] = data->byte;
		}
		break;
	case I2C_SMBUS_WORD_DATA:
		msg.cmd.xfer.length = 2;
		if (read_write == I2C_SMBUS_WRITE) {
			msg.cmd.length = 9;
			msg.cmd.xfer.data[0] = data->word & 0xff;
			msg.cmd.xfer.data[1] = data->word >> 8;
		}
		break;
	case I2C_SMBUS_I2C_BLOCK_DATA:
		msg.cmd.xfer.length = data->block[0];
		if (read_write == I2C_SMBUS_WRITE) {
			if (data->block[0] > ICC_MAX_WRITE_DATA) {
				dev_err(&adapter->dev,
					"transaction too large: %d\n",
					data->block[0]);
				return -E2BIG;
			}
			msg.cmd.length = 7 + data->block[0];
			memcpy(msg.cmd.xfer.data, &data->block[1],
			       data->block[0]);
		}
		break;
	default:
		dev_err(&adapter->dev, "unsupported transaction %d\n", size);
		return -ENOTSUPP;
	}

	msg.length = msg.cmd.length + 4;
	ret = ps4sb_icc_cmd(0x10, 0x0, &msg, msg.length, resultbuf,
			    sizeof(resultbuf));
	if (ret < err_off + 2 || ret > sizeof(resultbuf)) {
		dev_err(&adapter->dev, "icc command failed: %d\n", ret);
		return -EIO;
	}
	if (resultbuf[err_off] != 0 || resultbuf[err_off + 1] != 0) {
		dev_err(&adapter->dev, "i2c command failed: %d, %d\n",
			resultbuf[err_off], resultbuf[err_off + 1]);
		return -EIO;
	}

	if (read_write == I2C_SMBUS_READ) {
		switch (size) {
		case I2C_SMBUS_BYTE_DATA:
			data->byte = resultbuf[data_off];
			break;
		case I2C_SMBUS_WORD_DATA:
			data->word = resultbuf[data_off] |
				     (resultbuf[data_off + 1] << 8);
			break;
		case I2C_SMBUS_I2C_BLOCK_DATA:
			memcpy(&data->block[1], &resultbuf[data_off],
			       data->block[0]);
			break;
		}
	}

	return 0;
}

static u32 icc_i2c_functionality(struct i2c_adapter *adap)
{
	return I2C_FUNC_SMBUS_BYTE_DATA |
	       I2C_FUNC_SMBUS_WORD_DATA |
	       I2C_FUNC_SMBUS_I2C_BLOCK;
}

static const struct i2c_algorithm icc_i2c_algo = {
	.smbus_xfer = icc_i2c_smbus_xfer,
	.functionality = icc_i2c_functionality,
};

static int ps4_i2c_probe(struct platform_device *pdev)
{
	const struct ps4_i2c_pdata *pdata = dev_get_platdata(&pdev->dev);
	struct ps4_i2c *i2c;
	int ret;

	if (!pdata)
		return -EINVAL;

	i2c = devm_kzalloc(&pdev->dev, sizeof(*i2c), GFP_KERNEL);
	if (!i2c)
		return -ENOMEM;

	i2c->data_off = pdata->data_off;
	i2c->err_off = pdata->err_off;
	i2c->adap.owner = THIS_MODULE;
	i2c->adap.algo = &icc_i2c_algo;
	i2c->adap.dev.parent = &pdev->dev;
	strscpy(i2c->adap.name, "ps4-icc", sizeof(i2c->adap.name));
	i2c_set_adapdata(&i2c->adap, i2c);

	ret = i2c_add_adapter(&i2c->adap);
	if (ret < 0) {
		dev_err(&pdev->dev, "failed to add i2c adapter\n");
		return ret;
	}

	platform_set_drvdata(pdev, i2c);
	return 0;
}

static void ps4_i2c_remove(struct platform_device *pdev)
{
	struct ps4_i2c *i2c = platform_get_drvdata(pdev);

	if (i2c)
		i2c_del_adapter(&i2c->adap);
}

static struct platform_driver ps4_i2c_driver = {
	.probe = ps4_i2c_probe,
	.remove = ps4_i2c_remove,
	.driver = {
		.name = "ps4-i2c",
	},
};
module_platform_driver(ps4_i2c_driver);
