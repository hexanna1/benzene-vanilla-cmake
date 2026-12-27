/**
 * This stuff is shamelessly ripped from IT++.
 * Original copyright notice follows.
 *
 *---------------------------------------------------------------------------*
 *                                   IT++			             *
 *---------------------------------------------------------------------------*
 * Copyright (c) 1995-2001 by Tony Ottosson, Thomas Eriksson, Pål Frenger,   *
 * Tobias Ringström, and Jonas Samuelsson.                                   *
 *                                                                           *
 * Permission to use, copy, modify, and distribute this software and its     *
 * documentation under the terms of the GNU General Public License is hereby *
 * granted. No representations are made about the suitability of this        *
 * software for any purpose. It is provided "as is" without expressed or     *
 * implied warranty. See the GNU General Public License for more details.    *
 *---------------------------------------------------------------------------*/

#include "mat.hpp"
#include "vec.hpp"

#include <cassert>
#include <cmath>

static void lu(const Mat<double> &X, Mat<double> &U, Vec<int> &p)
{
  assert(X.ys() == X.xs());
  
  int u, k, i, j, n = X.ys();
  double Umax;

  // temporary matrix
  U = X;

  p.setSize(n);

  for(k = 0; k < n - 1; k++) {
    // determine u.  Alt. u=max_index(abs(U(k,n-1,k,k)));
    u = k;
    Umax = fabs(U(k, k));
    for(i = k + 1; i < n; i++) {
      if(fabs(U(k, i)) > Umax) {
        Umax=fabs(U(k, i));
        u=i;
      }
    }
    U.swapRows(k, u);
    p(k) = u;

    if(U(k, k) != 0.) {
      //U(k+1,n-1,k,k)/=U(k,k);
      // Should be:  U(k+1,n-1,k+1,n-1)-=U(k+1,n-1,k,k)*U(k,k,k+1,n-1);
      // but this is too slow.
      // Instead work directly on the matrix data-structure.
      const double* pivot = U.data() + k * n;
      for(i = k + 1; i < n; i++) {
        double* row = U.data() + i * n;
        if(row[k] == 0.)
          continue;
        const double factor = row[k] /= pivot[k];
        for(j = k + 1; j < n; j++)
          row[j] -= factor * pivot[j];
      }
    }
    
  }
  
  p(n - 1) = n - 1;
  
  // Store L below U. Its unit diagonal is implicit.
}

static void interchangePermutations(Vec<double> &b, const Vec<int> &p)
{
  assert(b.size() == p.size());
  double temp;
  
  for(int k = 0; k < b.size(); k++) {
    SWAP(b(k), b(p(k)), temp);
  }
}

static void forwardSubstitution(const Mat<double> &lu, const Vec<double> &b,
                                Vec<double> &x)
{
  assert(lu.ys() == lu.xs() && lu.xs() == b.size() && b.size() == x.size());
  const int n = lu.ys();

  x(0) = b(0);
  for(int i = 1; i < n; i++) {
    const double* row = lu.data() + i * lu.xs();
    double sum = 0;
    for(int j = 0; j < i; j++)
      sum += row[j] * x(j);
    x(i) = b(i) - sum;
  }
}

static void backwardSubstitution(const Mat<double> &U, const Vec<double> &b,
                                 Vec<double> &x)
{
  assert(U.ys() == U.xs() && U.xs() == b.size() && b.size() == x.size());
  int n = U.ys(), i, j, iPos;
  double temp;

  x(n - 1) = b(n - 1) / U(n - 1, n - 1);
  if(std::isnan(x(n - 1)))
     x(n - 1) = 0.;
  for(i = n - 2; i >= 0; i--) {
    // Should be: x(i)=((b(i)-U(i,i,i+1,n-1)*x(i+1,n-1))/U(i,i))(0);
    // but this is too slow.
    temp = 0;
    iPos = i * U.xs();
    for(j = i + 1; j < n; j++) {
      temp += U.data()[iPos + j] * x(j);
    }
    x(i) = (b(i) - temp) / U.data()[iPos + i];
    if(std::isnan(x(i)))
       x(i) = 0.;
  }
}

Vec<double> lsSolve(const Mat<double> &A, const Vec<double> &b)
{
  Mat<double> factors;
  Vec<int> p;
  Vec<double> btemp(b);
  Vec<double> x(A.ys());

  lu(A, factors, p);
  interchangePermutations(btemp, p);
  // Solve Ly=b, Here y=x
  forwardSubstitution(factors, btemp, x);
  // Solve Ux=y, Here x=y
  backwardSubstitution(factors, x, x);
  return x;
}
