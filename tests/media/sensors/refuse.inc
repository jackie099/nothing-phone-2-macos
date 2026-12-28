// Instead of share_test.cpp's main. Bit 20 makes 19:16 count; any other bit of SMMU_CR0 is a setup that nobody here has checked.
int main() {
    unsigned wrong=0;
    for (unsigned bit=0;bit<32;bit++) if (bit<16||bit>19) {
        before_wifi(0); reg(0)=0x290406^(1u<<bit);
        const bool sound=Audio::start(),sensors=Arena::start(),wifi=Wifi::start();
        if (sound||sensors||wifi) {printf("FAIL bit %u: sound=%d sensors=%d wifi=%d\n",bit,sound,sensors,wifi); wrong++;}
    }
    puts(wrong?"FAIL CR0 bits":"any other bit of SMMU_CR0 changed (28 of them): refused by all three");
    return !!wrong;
}
