# Third-party notices

Code and tables that others wrote and this repository contains, with the licence they keep. The MIT
licence in [`LICENSE`](LICENSE) covers the author's own code only. It does not cover market data, papers,
books or trademarks either, which belong to their owners (see the README's License section).

The npm packages the website ships are not listed here: each build of the front end writes their
licences to `third-party-notices.txt` (`web/scripts/third-party-notices.ts`), linked from the site's
legal notice.

## Sobol direction numbers

`src/utils/data/sobol_directions.cpp` is generated from `new-joe-kuo-6.21201`, by Stephen Joe and
Frances Y. Kuo (<https://web.maths.unsw.edu.au/~fkuo/sobol/>).

> Copyright (c) 2008, Frances Y. Kuo and Stephen Joe
> All rights reserved.
>
> Redistribution and use in source and binary forms, with or without modification, are permitted
> provided that the following conditions are met:
>
> - Redistributions of source code must retain the above copyright notice, this list of conditions
>   and the following disclaimer.
> - Redistributions in binary form must reproduce the above copyright notice, this list of conditions
>   and the following disclaimer in the documentation and/or other materials provided with the
>   distribution.
> - Neither the names of the copyright holders nor the names of the University of New South Wales and
>   the University of Waikato and its contributors may be used to endorse or promote products derived
>   from this software without specific prior written permission.
>
> THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
> INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
> PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY DIRECT,
> INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
> PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
> HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
> (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
> ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## "Let's Be Rational"

`include/quantModeling/engines/analytic/lets_be_rational.hpp` and
`src/engines/analytic/lets_be_rational.cpp` port Peter Jäckel's reference code. His notice is kept in
both files.

## EBA benchmarking figures

`api/tests/data/frtb_eba_*.json` hold figures of the European Banking Authority, used as test
references. Their terms are in [`frtb_eba_2025.NOTICE`](api/tests/data/frtb_eba_2025.NOTICE).
