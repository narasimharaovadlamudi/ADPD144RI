#include <linux/module.h>   //modules 
#include <linux/i2c.h>      //i2c function
#include <linux/device.h>   //deices for sys
#include <linux/delay.h>    //sleep and delays
#include <linux/mutex.h>    //i2c thread protection

#define ADPD144RI_ADDR 0x64   //slave address
/*
* Holds per-device data.
* client → Pointer to the I2C client representing the device.
* lock → Mutex to avoid concurrent access to the sensor (like a traffic light for I2C commands).
*/
struct adpd144ri_data {
    struct i2c_client *client; 
    struct mutex lock;
};

static int adpd144ri_write(struct i2c_client *client, u8 reg, u16 val) //client //register //write value
{
    u8 buf[3] = { reg, val >> 8, val & 0xFF };  //reg //first byte //low byte
    int ret = i2c_master_send(client, buf, 3);  //i2c master buffer 
    if (ret != 3) { 
        dev_err(&client->dev, "I2C write 0x%02x failed: %d\n", reg, ret);
        return ret;
    }
    return 0;
}

static int adpd144ri_read(struct i2c_client *client, u8 reg, u16 *val)
{
    u8 regbuf = reg;
    u8 data[2];
    int ret;

    ret = i2c_master_send(client, &regbuf, 1);
    if (ret != 1) return ret;
    
    ret = i2c_master_recv(client, data, 2);
    if (ret != 2) return ret;
    
    *val = (data[0] << 8) | data[1];
    return 0;
}

static int adpd144ri_read_channels(struct i2c_client *client, uint32_t *red, uint32_t *ir)
{
    struct adpd144ri_data *data = dev_get_drvdata(&client->dev);  // ← FIXED!
    uint16_t ch_red_l, ch_red_h, ch_ir_l, ch_ir_h;
    int ret;
    
    mutex_lock(&data->lock);  // ← Now safe!
    
    ret = adpd144ri_write(client, 0x5F, 0x0006);
    if (ret) goto unlock;
    
    ret |= adpd144ri_read(client, 0x72, &ch_red_l);
    ret |= adpd144ri_read(client, 0x76, &ch_red_h);
    ret |= adpd144ri_read(client, 0x73, &ch_ir_l);
    ret |= adpd144ri_read(client, 0x77, &ch_ir_h);
    
    *red = ((uint32_t)ch_red_h << 16) | ch_red_l;
    *ir  = ((uint32_t)ch_ir_h << 16) | ch_ir_l;
    
    adpd144ri_write(client, 0x5F, 0x0000);
    
unlock:
    mutex_unlock(&data->lock);
    return ret;
}

// FULL SpO2 config (your userspace)
static int adpd144ri_configure_full(struct i2c_client *client)
{
    static const struct { u8 reg; u16 val; } config[] = {
        {0x10, 0x0001}, {0x02, 0x0005}, {0x01, 0x009F}, {0x11, 0x30A9},
        {0x12, 0x0102}, {0x15, 0x0330}, {0x14, 0x0116}, {0x18, 0x3FFF},
        {0x19, 0x3FFF}, {0x1A, 0x1FF0}, {0x1B, 0x1FF0}, {0x1E, 0x3FFF},
        {0x1F, 0x3FFF}, {0x20, 0x1FF0}, {0x21, 0x1FF0}, {0x23, 0x3005},
        {0x24, 0x3007}, {0x25, 0x0207}, {0x30, 0x0319}, {0x31, 0x0813},
        {0x35, 0x0319}, {0x36, 0x0813}, {0x39, 0x21F3}, {0x3B, 0x21F3},
        {0x42, 0x1C36}, {0x44, 0x1C36}, {0x4E, 0x0040}, {0x4B, 0x0080},
        {0x10, 0x0002}
    };
    
    int i, ret;
    
    for (i = 0; i < ARRAY_SIZE(config); i++) {
        ret = adpd144ri_write(client, config[i].reg, config[i].val);
        if (ret) return ret;
    }
    
    msleep(100);
    return 0;
}

static ssize_t red_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct i2c_client *client = to_i2c_client(dev);
    uint32_t red, ir;
    
    if (!adpd144ri_read_channels(client, &red, &ir))
        return sprintf(buf, "0x%06X\n", red);
    return sprintf(buf, "ERROR\n");
}
static DEVICE_ATTR_RO(red);

static ssize_t ir_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct i2c_client *client = to_i2c_client(dev);
    uint32_t red, ir;
    
    if (!adpd144ri_read_channels(client, &red, &ir))
        return sprintf(buf, "0x%06X\n", ir);
    return sprintf(buf, "ERROR\n");
}
static DEVICE_ATTR_RO(ir);

static struct attribute *adpd144ri_attrs[] = {
    &dev_attr_red.attr, &dev_attr_ir.attr, NULL,
};
ATTRIBUTE_GROUPS(adpd144ri);

static int adpd144ri_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
    struct adpd144ri_data *data;
    int ret;
    
    data = devm_kzalloc(&client->dev, sizeof(*data), GFP_KERNEL);
    if (!data) return -ENOMEM;
    
    data->client = client;
    mutex_init(&data->lock);
    dev_set_drvdata(&client->dev, data);  // ← FIXED: Before probe!
    
    dev_info(&client->dev, "Probing ADPD144RI...");
    
    ret = adpd144ri_configure_full(client);
    if (ret) {
        dev_err(&client->dev, "Config failed");
        return ret;
    }
    
    ret = sysfs_create_groups(&client->dev.kobj, adpd144ri_groups);
    if (ret) return ret;
    
    dev_info(&client->dev, "ADPD144RI READY! sysfs:{red,ir}");
    return 0;
}

static void adpd144ri_remove(struct i2c_client *client)
{
    sysfs_remove_groups(&client->dev.kobj, adpd144ri_groups);
    dev_info(&client->dev, "ADPD144RI removed");
}

static const struct i2c_device_id adpd144ri_id[] = {{"adpd144ri", 0}, {}};
MODULE_DEVICE_TABLE(i2c, adpd144ri_id);

static const struct of_device_id adpd144ri_of_match[] = {
    { .compatible = "adi,adpd144ri" }, {}
};
MODULE_DEVICE_TABLE(of, adpd144ri_of_match);

static struct i2c_driver adpd144ri_driver = {
    .driver = {.name = "adpd144ri", .of_match_table = adpd144ri_of_match},
    .probe = adpd144ri_probe,
    .remove = adpd144ri_remove,
    .id_table = adpd144ri_id,
};

module_i2c_driver(adpd144ri_driver);

MODULE_AUTHOR("Narasimha");
MODULE_DESCRIPTION("ADPD144RI SpO2 Driver");
MODULE_LICENSE("GPL");

