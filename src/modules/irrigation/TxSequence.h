#pragma once
#include <stdint.h>

// Contador de envio. As estações descartam seq já visto, então ele nunca pode recuar num reboot: reserva
// blocos na flash e, ao ligar, continua a partir do fim do último bloco reservado.
class TxSequence
{
  public:
    static constexpr uint32_t BLOCK = 256;
    // Sem valor salvo: acima do que o contador antigo, que recomeçava em 0, terá alcançado.
    static constexpr uint32_t FIRST = 1000000;

    void begin(uint32_t savedLimit) { last = limit = savedLimit ? savedLimit : FIRST; }
    uint32_t operator++() { return ++last; }
    operator uint32_t() const { return last; }

    // true = salvar `out` agora. Pede o próximo bloco com meio de folga, porque a gravação é assíncrona.
    bool takeReservation(uint32_t &out)
    {
        if ((int32_t)(limit - last) >= (int32_t)(BLOCK / 2))
            return false;
        limit = last + BLOCK;
        out = limit;
        return true;
    }

  private:
    uint32_t last = 0;
    uint32_t limit = 0;
};
