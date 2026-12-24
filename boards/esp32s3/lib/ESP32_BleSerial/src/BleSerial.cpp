#include "BleSerial.h"
#include <cstdint>
using namespace std;

static const char* TAG = "BLESer";


class SecurityCallbacks : public BLESecurityCallbacks {
		uint32_t ble_pin;

    uint32_t onPassKeyRequest() {
        // Return a passkey value that the user should enter on the peer device
        ESP_LOGE(TAG, "passkey rq, sending: %d\n", ble_pin);

				return ble_pin;
    }
    
    void onPassKeyNotify(uint32_t pass_key) {
        // Display this passkey to the user
        ESP_LOGE(TAG, "The passkey is: %d\n", pass_key);
    }
    
    bool onSecurityRequest() {
        // Return true to accept the security request
        return true;
    }
    
    void onAuthenticationComplete(esp_ble_auth_cmpl_t cmpl) {
        if (cmpl.success) {
            ESP_LOGE(TAG, "Authentication successful");
        } else {
            ESP_LOGE(TAG, "Authentication failed");
        }
    }
    
    bool onConfirmPIN(uint32_t pin) {
        // Return true to confirm the PIN value
            ESP_LOGE(TAG, "onConfirmPIN: %d\n", pin);

				return pin == ble_pin;
    }

public:
		SecurityCallbacks(uint32_t pin): ble_pin(pin) {};
};

// class SecurityCallbacks : public BLESecurityCallbacks {
//     uint32_t onPassKeyRequest() override {
//         return PASSKEY; // Sent to the peer during pairing
//     }

//     void onPassKeyNotify(uint32_t passkey) override {
//         ESP_LOGE(TAG, "Pairing PIN: %06d\n", passkey);
//     }

//     bool onConfirmPIN(uint32_t passkey) override {
//         return passkey == PASSKEY; // Numeric comparison pairing
//     }

//     bool onSecurityRequest() override {
//         return true;
//     }

//     void onAuthenticationComplete(esp_ble_auth_cmpl_t cmpl) override {
//         Serial.printf("Auth %s\n", authenticated ? "OK" : "FAILED");
//     }
// };

bool BleSerial::connected()
{
	return Server->getConnectedCount() > 0;
}

void BleSerial::onConnect(BLEServer *pServer)
{
	bleConnected = true;
	if (enableLed)
		digitalWrite(ledPin, HIGH);
}

void BleSerial::onDisconnect(BLEServer *pServer)
{
	bleConnected = false;
	if (enableLed)
		digitalWrite(ledPin, LOW);
	Server->startAdvertising();
}

int BleSerial::read()
{
	uint8_t result = this->receiveBuffer.pop();
	if (result == (uint8_t)'\n')
	{
		this->numAvailableLines--;
	}
	return result;
}

size_t BleSerial::readBytes(uint8_t *buffer, size_t bufferSize)
{
	int i = 0;
	while (i < bufferSize && available())
	{
		buffer[i] = this->receiveBuffer.pop();
		i++;
	}
	return i;
}

int BleSerial::peek()
{
	if (this->receiveBuffer.getLength() == 0)
		return -1;
	return this->receiveBuffer.get(0);
}

int BleSerial::available()
{
	return this->receiveBuffer.getLength();
}

size_t BleSerial::print(const char *str)
{
	if (Server->getConnectedCount() <= 0)
	{
		return 0;
	}

	size_t written = 0;
	for (size_t i = 0; str[i] != '\0'; i++)
	{
		written += this->write(str[i]);
	}
	flush();
	return written;
}

size_t BleSerial::write(const uint8_t *buffer, size_t bufferSize)
{
	if (Server->getConnectedCount() <= 0)
	{
		return 0;
	}

	if (maxTransferSize < MIN_MTU)
	{
		int oldTransferSize = maxTransferSize;
		peerMTU = Server->getPeerMTU(Server->getConnId()) - 5;
		maxTransferSize = peerMTU > BLE_BUFFER_SIZE ? BLE_BUFFER_SIZE : peerMTU;

		if (maxTransferSize != oldTransferSize)
		{
			log_e("Max BLE transfer size set to %u", maxTransferSize);
		}
	}

	if (maxTransferSize < MIN_MTU)
	{
		return 0;
	}

	size_t written = 0;
	for (int i = 0; i < bufferSize; i++)
	{
		written += this->write(buffer[i]);
	}
	flush();
	return written;
}

size_t BleSerial::write(uint8_t byte)
{
	if (Server->getConnectedCount() <= 0)
	{
		return 0;
	}
	this->transmitBuffer[this->transmitBufferLength] = byte;
	this->transmitBufferLength++;
	if (this->transmitBufferLength == maxTransferSize)
	{
		flush();
	}
	return 1;
}

void BleSerial::flush()
{
	if (this->transmitBufferLength > 0)
	{
		TxCharacteristic->setValue(this->transmitBuffer, this->transmitBufferLength);
		this->transmitBufferLength = 0;
	}
	this->lastFlushTime = millis();
	TxCharacteristic->notify(true);
}

void BleSerial::begin(const char *name, bool enable_led, int led_pin)
{
	enableLed = enable_led;
	ledPin = led_pin;

	if (enableLed)
	{
		pinMode(ledPin, OUTPUT);
	}

	ConnectedDeviceCount = 0;
	BLEDevice::init(name);

 
	// Set encryption level
	BLEDevice::setEncryptionLevel(ESP_BLE_SEC_ENCRYPT);
	
	// Set security callbacks
	BLEDevice::setSecurityCallbacks(new SecurityCallbacks(ble_pin));
	

	// BLESecurity *pSecurity = new BLESecurity();
	// pSecurity->setStaticPIN(1);
	// pSecurity->setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);

	Server = BLEDevice::createServer();
	Server->setCallbacks(this);

	SetupSerialService();

	pAdvertising = BLEDevice::getAdvertising();
	pAdvertising->addServiceUUID(BLE_SERIAL_SERVICE_UUID);
	pAdvertising->setScanResponse(true);
	pAdvertising->setMinPreferred(0x06);
	pAdvertising->setMinPreferred(0x12);
	pAdvertising->start();

 
	// Configure security parameters
	BLESecurity *pSecurity = new BLESecurity();
	// pSecurity->setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);
	pSecurity->setAuthenticationMode(ESP_LE_AUTH_BOND | ESP_LE_AUTH_REQ_MITM);
	pSecurity->setCapability(ESP_IO_CAP_OUT);
	pSecurity->setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);

}

void BleSerial::end()
{
	BLEDevice::deinit();
}

void BleSerial::onWrite(BLECharacteristic *pCharacteristic)
{
	if (pCharacteristic == RxCharacteristic)   // preOBD patch (#714): one characteristic, no UUID string match
	{
		std::string value = pCharacteristic->getValue();

		for (int i = 0; i < value.length(); i++)
			receiveBuffer.add(value[i]);
	}
}

void BleSerial::SetupSerialService()
{
	// characteristic property is what the other device does.

	SerialService = Server->createService(BLE_SERIAL_SERVICE_UUID);

	// preOBD patch (#714): one FFE1 characteristic for both directions, as an
	// HM-10 has (BleSerial.h). Write with and without response: OBD apps use
	// either.
	RxCharacteristic = SerialService->createCharacteristic(
		BLE_RX_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE |
		BLECharacteristic::PROPERTY_WRITE_NR | BLECharacteristic::PROPERTY_NOTIFY);

		
	TxCharacteristic = RxCharacteristic;

	// preOBD patch (#709): plain READ/WRITE, not *_ENCRYPTED. Upstream asks for
	// an encrypted link but sets up no pairing, so a central that doesn't
	// start pairing itself (macOS, so Chrome's Web Bluetooth there) has every
	// write refused. preOBD's S3 BLE is a transparent text console, like an
	// HM-10 (ARCHITECTURE §6.4), which isn't encrypted either.
	
	//  RxCharacteristic->setAccessPermissions((esp_gatt_perm_t)(ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED));
	RxCharacteristic->setAccessPermissions(ESP_GATT_PERM_READ_ENC_MITM |
                               ESP_GATT_PERM_WRITE_ENC_MITM);


	BLE2902 *cccd = new BLE2902();
	// subscribing to notifications is a write to this descriptor, so protect it too
	cccd->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED);

	RxCharacteristic->addDescriptor(cccd);
	RxCharacteristic->setCallbacks(this);
	SerialService->start();
}

BleSerial::BleSerial()
{
}
